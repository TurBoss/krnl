// Host tests of the Tegra driver core: power partitions, SMMU/GART, host1x CDMA and sync points, gr2d
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "host_alloc.h"
#include "emu.h"
#include <random>

using namespace fb::tegra;

static int g_fail = 0, g_checks = 0;
#define CHECK(c)                                                                            \
    do {                                                                                    \
        ++g_checks;                                                                         \
        if (!(c)) ++g_fail, std::fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c);    \
    } while (0)

namespace {

Soc soc_of(bool t30) {
    Soc s;
    s.chip = t30 ? Chip::kTegra30 : Chip::kTegra20;
    s.car = emu::kCar, s.pmc = emu::kPmc, s.mc = emu::kMc;
    return s;
}

struct Rig {
    emu::Model m;
    Device d;
    explicit Rig(bool t30 = true) : m(64u << 20, t30) {
        emu::install(m);
        d.soc = soc_of(t30);
        d.host.base = emu::kHost1x;
        d.pages = emu::page_source(m);
    }
    ~Rig() { device_fini(d); }
    bool init() { return d.mmu.init(d.soc, emu::table_alloc(m)) && device_init(d); }
};

void test_partition() {
    emu::Model m;
    emu::install(m);
    const Soc s = soc_of(true);
    const uint32_t clks[] = {kClkGr3d};
    CHECK(!partition_on(s, kPart3d));
    CHECK(partition_power_up(s, kPart3d, clks, 1, 12));
    CHECK(partition_on(s, kPart3d));
    // Linux order: MC flush, reset, toggle, clock, clamp off, reset off, MC flush off
    const std::vector<std::string> want = {"mc 200=00001000", "car 300=01000000", "pmc 30=00000101", "car 320=01000000",
                                           "pmc 34=00000002", "car 304=01000000", "mc 200=00000000"};
    CHECK(m.log == want);
    // Already on: no toggle
    m.log.clear();
    CHECK(partition_power_up(s, kPart3d, clks, 1, ~0u));
    for (const auto& e : m.log) CHECK(e.rfind("pmc 30=", 0) != 0);
    // Banks: gr3d2 (98) in bank V
    m.log.clear();
    clk_enable(s, kClkGr3d2, true);
    rst_assert(s, kClkGr3d2, false);
    clk_enable(s, kClkHdmi, false);
    CHECK((m.log == std::vector<std::string>{"car 440=00000004", "car 434=00000004", "car 32c=00080000"}));
}

void test_smmu() {
    Rig r;
    CHECK(r.d.mmu.init(r.d.soc, emu::table_alloc(r.m)));
    CHECK((r.m.reg(emu::kMc + smmu::kConfig) & 1u) == 1u);
    CHECK((r.m.reg(emu::kMc + 0x24c) & smmu::kAsidEnable) && (r.m.reg(emu::kMc + 0x250) & smmu::kAsidEnable));
    CHECK((r.m.reg(emu::kMc + 0x228) & smmu::kClientMask0) == smmu::kClientMask0);
    std::vector<uint64_t> bus = {0x80123000, 0x80400000, 0x81000000, 0x80007000};
    const uint32_t iova = 0x003FE000; // crosses a 4 MiB page directory entry
    CHECK(r.d.mmu.map(iova, bus.data(), 4));
    for (uint32_t i = 0; i < 4; ++i) {
        uint64_t a = 0, b = 0;
        CHECK(r.d.mmu.translate(iova + i * kPage + 0x10, a) && a == bus[i] + 0x10);
        CHECK(r.m.translate(iova + i * kPage + 0x10, b, 0x24c, 0x228, 11) && b == a);
    }
    r.d.mmu.unmap(iova + kPage, kPage);
    uint64_t a = 0;
    CHECK(!r.d.mmu.translate(iova + kPage, a));
    CHECK(r.d.mmu.translate(iova + 2 * kPage, a) && a == bus[2]);
    CHECK(!r.m.translate(iova + kPage, a, 0x24c, 0x228, 11) && r.m.error == "SMMU PTE fault");
    r.m.error.clear();
    // Out of the window and unaligned bus addresses are refused
    CHECK(!r.d.mmu.map(0, bus.data(), 1));
    const uint64_t odd = 0x80000800;
    CHECK(!r.d.mmu.map(0x10000000, &odd, 1));
    const uint64_t high = 0x100000000ull;
    CHECK(!r.d.mmu.map(0x10000000, &high, 1));
}

void test_gart() {
    Rig r(false);
    CHECK(r.d.mmu.init(r.d.soc, emu::table_alloc(r.m)));
    CHECK(r.d.mmu.base() == gart::kBase && r.d.mmu.size() == gart::kSize);
    const uint64_t bus[2] = {0x00200000, 0x00105000};
    CHECK(r.d.mmu.map(gart::kBase + 0x10000, bus, 2));
    uint64_t a = 0, b = 0;
    CHECK(r.d.mmu.translate(gart::kBase + 0x11004, a) && a == 0x00105004);
    CHECK(r.m.translate(gart::kBase + 0x11004, b, 0, 0, 0) && b == a);
    CHECK(!r.d.mmu.map(gart::kBase - kPage, bus, 1));
    const uint64_t high = 0x80000000u; // the valid bit
    CHECK(!r.d.mmu.map(gart::kBase, &high, 1));
}

void test_host1x() {
    Rig r;
    CHECK(r.init());
    CHECK(r.m.ch[kChannel2d].start == r.d.pb2d.iova && r.m.ch[kChannel2d].end == 4096u + 4u);
    // Enough jobs to wrap the push buffer several times (RESTART at its end)
    uint32_t fence = 0;
    for (int i = 0; i < 2000; ++i) {
        Stream s;
        CHECK(stream_begin(r.d, s, 4));
        if (i % 3 == 0) {
            s.push(op::imm(kIncrSyncpt, incr_syncpt(kCondImmediate, kSyncpt2d)));
            ++s.incrs;
        }
        CHECK(stream_submit(r.d, r.d.gr2d, kClassGr2d, s, fence));
        CHECK(wait_fence(r.d, r.d.gr2d, fence));
    }
    CHECK(r.m.error.empty());
    CHECK(r.m.syncpt[kSyncpt2d] == fence && fence == 2000u + 667u);
    CHECK(r.d.chunks.size() == 1); // reused once its fence passed
    // A job larger than one gather
    Stream s;
    CHECK(stream_begin(r.d, s, 20000));
    for (uint32_t i = 0; i < 9999; ++i) s.push(op::imm(0x123, i & 0xFFFFu)), s.push(op::kNop);
    CHECK(stream_submit(r.d, r.d.gr3d, kClassGr3d, s, fence));
    CHECK(wait_fence(r.d, r.d.gr3d, fence) && r.m.gr3d.size() == 9999 && r.m.gr3d[9998].value == 9998);
    CHECK(r.m.error.empty());
    // Host CPU increment
    const uint32_t v = syncpt_read(r.d.host, 5);
    syncpt_cpu_incr(r.d.host, 5);
    CHECK(syncpt_read(r.d.host, 5) == v + 1);
    CHECK(syncpt_passed(1, 0xFFFFFFF0u) && !syncpt_passed(0xFFFFFFF0u, 1));
}

// CPU reference of a surface's pixels
uint32_t px_get(const Bo& bo, const Surface& s, uint32_t x, uint32_t y) {
    uint32_t v = 0;
    const uint32_t o = s.tiled ? tiled_offset(s.pitch, x * s.cpp, y) : y * s.pitch + x * s.cpp;
    std::memcpy(&v, bo.cpu + o, s.cpp);
    return v;
}
void px_set(Bo& bo, const Surface& s, uint32_t x, uint32_t y, uint32_t v) {
    const uint32_t o = s.tiled ? tiled_offset(s.pitch, x * s.cpp, y) : y * s.pitch + x * s.cpp;
    std::memcpy(bo.cpu + o, &v, s.cpp);
}

bool run(Rig& r, const std::function<bool(Stream&)>& emit) {
    Stream s;
    uint32_t fence = 0;
    return stream_begin(r.d, s, 64) && emit(s) && stream_submit(r.d, r.d.gr2d, kClassGr2d, s, fence) &&
           wait_fence(r.d, r.d.gr2d, fence) && r.m.error.empty();
}

Surface make_surface(Rig& r, Bo& bo, uint32_t w, uint32_t h, uint32_t cpp, bool tiled) {
    Surface s;
    s.width = w, s.height = h, s.cpp = cpp, s.tiled = tiled;
    s.pitch = tiled ? align_up(w * cpp, kTiledPitchAlign) : align_up(w * cpp, 64);
    CHECK(bo_alloc(r.d, surface_bytes(s.pitch, h, tiled), bo));
    std::memset(bo.cpu, 0, bo.bytes);
    s.iova = bo.iova;
    return s;
}

void test_gr2d() {
    Rig r;
    CHECK(r.init());
    std::mt19937 rng(7);
    for (uint32_t cpp : {1u, 2u, 4u})
        for (bool tiled : {false, true}) {
            Bo bo;
            const Surface s = make_surface(r, bo, 100, 37, cpp, tiled);
            const uint32_t color = 0xA1B2C3D4u & (cpp == 4 ? ~0u : (1u << (8 * cpp)) - 1u);
            CHECK(run(r, [&](Stream& st) { return gr2d_fill(st, s, 3, 5, 61, 30, color); }));
            bool ok = true;
            for (uint32_t y = 0; y < s.height; ++y)
                for (uint32_t x = 0; x < s.width; ++x) {
                    const bool in = x >= 3 && x < 64 && y >= 5 && y < 35;
                    ok &= px_get(bo, s, x, y) == (in ? color : 0u);
                }
            CHECK(ok);
            bo_free(r.d, bo);
        }
    // Copies linear -> tiled -> linear keep every pixel
    Bo la, tb, lc;
    const Surface a = make_surface(r, la, 77, 50, 4, false), t = make_surface(r, tb, 77, 50, 4, true),
                  c = make_surface(r, lc, 77, 50, 4, false);
    for (uint32_t y = 0; y < 50; ++y)
        for (uint32_t x = 0; x < 77; ++x) px_set(la, a, x, y, rng());
    CHECK(run(r, [&](Stream& st) { return gr2d_copy(st, t, 0, 0, a, 0, 0, 77, 50); }));
    CHECK(run(r, [&](Stream& st) { return gr2d_copy(st, c, 0, 0, t, 0, 0, 77, 50); }));
    bool same = true;
    for (uint32_t y = 0; y < 50; ++y)
        for (uint32_t x = 0; x < 77; ++x) same &= px_get(la, a, x, y) == px_get(lc, c, x, y) && px_get(la, a, x, y) == px_get(tb, t, x, y);
    CHECK(same);
    // Overlapping copies inside one surface (scrolling) in all four directions
    const int moves[4][2] = {{5, 3}, {-4, 2}, {3, -6}, {-2, -1}};
    for (const auto& mv : moves) {
        for (uint32_t y = 0; y < 50; ++y)
            for (uint32_t x = 0; x < 77; ++x) px_set(la, a, x, y, y << 16 | x);
        std::vector<uint32_t> ref(77 * 50);
        for (uint32_t y = 0; y < 50; ++y)
            for (uint32_t x = 0; x < 77; ++x) ref[y * 77 + x] = px_get(la, a, x, y);
        const uint32_t sx = mv[0] < 0 ? static_cast<uint32_t>(-mv[0]) : 0, sy = mv[1] < 0 ? static_cast<uint32_t>(-mv[1]) : 0;
        const uint32_t dx = mv[0] > 0 ? static_cast<uint32_t>(mv[0]) : 0, dy = mv[1] > 0 ? static_cast<uint32_t>(mv[1]) : 0;
        const uint32_t w = 77 - (sx + dx), h = 50 - (sy + dy);
        std::vector<uint32_t> exp = ref;
        for (uint32_t y = 0; y < h; ++y)
            for (uint32_t x = 0; x < w; ++x) exp[(dy + y) * 77 + dx + x] = ref[(sy + y) * 77 + sx + x];
        CHECK(run(r, [&](Stream& st) { return gr2d_copy(st, a, dx, dy, a, sx, sy, w, h); }));
        bool ok = true;
        for (uint32_t y = 0; y < 50; ++y)
            for (uint32_t x = 0; x < 77; ++x) ok &= px_get(la, a, x, y) == exp[y * 77 + x];
        CHECK(ok);
    }
    // Bad arguments
    Stream s;
    CHECK(stream_begin(r.d, s, 64));
    CHECK(!gr2d_fill(s, a, 70, 0, 8, 1, 0));
    CHECK(!gr2d_copy(s, a, 0, 0, make_surface(r, lc, 10, 10, 2, false), 0, 0, 4, 4));
    Surface bad = t;
    bad.pitch = 77 * 4 + 4;
    CHECK(!gr2d_fill(s, bad, 0, 0, 1, 1, 0));
    CHECK(r.m.fills == 6 && r.m.copies == 6);
}

} // namespace

int main() {
    test_partition();
    test_smmu();
    test_gart();
    test_host1x();
    test_gr2d();
    std::printf("%s: %d checks, %d failed\n", g_fail ? "FAIL" : "PASS", g_checks, g_fail);
    return g_fail != 0;
}
