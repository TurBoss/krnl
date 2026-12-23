// Host test of the Kepler driver: probe, VRAM and VM layout, PFIFO channels and copy engine 2D on the simulator
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "sim.h"
#include "drivers/nv-kepler/kep.h"
#include "drivers/nv-common/vm_gf100.h"

#include <cstdio>
#include <cstring>
#include <random>
#include <string>
#include <vector>

namespace fb {
FbDev* probe_nv_kepler_pci(abi::IoRing& ring, const abi::PciDevInfo& pinfo);
}

namespace {

sim::Gpu* g_sim = nullptr;
int g_fail = 0, g_checks = 0;

#define CHECK(c, ...)                                                                                                  \
    do {                                                                                                               \
        ++g_checks;                                                                                                    \
        if (!(c)) {                                                                                                    \
            ++g_fail;                                                                                                  \
            std::printf("FAIL %s:%d: %s: ", __FILE__, __LINE__, #c);                                                   \
            std::printf(__VA_ARGS__);                                                                                  \
            std::printf("\n");                                                                                         \
        }                                                                                                              \
    } while (0)

// Device info table words as nouveau gk104_top_parse reads them: ENGINE_TYPE, DATA, ENUM, chained by bit 31.
struct TopEngine {
    uint32_t type, addr, engine, runlist, intr, reset;
};
std::vector<uint32_t> top_table(const std::vector<TopEngine>& es) {
    std::vector<uint32_t> t;
    for (const auto& e : es) {
        t.push_back(0x80000000 | e.type << 2 | 3);
        t.push_back(0x80000000 | (e.addr & 0x00fff000) | 1);
        t.push_back(e.engine << 26 | 0x20 | e.runlist << 21 | 0x10 | e.intr << 15 | 0x08 | e.reset << 9 | 0x04 | 2);
    }
    return t;
}

// GR shares runlist 0 with CE2 here; whether the boards do so is open, the driver picks a CE with its own runlist.
std::vector<uint32_t> kepler_top() {
    return top_table({{0, 0x400000, 0, 0, 12, 12}, {1, 0x104000, 1, 1, 5, 6}, {2, 0x105000, 2, 2, 6, 7},
                      {3, 0x106000, 3, 0, 7, 21}});
}

struct Case {
    sim::Config cfg;
    uint64_t lower, upper;
    uint32_t ltc_nr;
};

std::vector<Case> cases() {
    return {
        {{"gk104", 0x0e4, 4, 1, {64, 64, 64, 64}, 64ull << 20, kepler_top(), 0x7}, 256ull << 20, 0, 4},
        // mixed density: 128 + 128 + 64 MiB, the uniform 192 MiB low and 128 MiB above 8 GiB
        {{"gk106", 0x0e6, 3, 1, {128, 128, 64}, 64ull << 20, kepler_top(), 0x7}, 192ull << 20, 128ull << 20, 3},
        {{"gk110", 0x0f0, 2, 2, {64, 64, 64, 64}, 128ull << 20, kepler_top(), 0x7}, 256ull << 20, 0, 2},
        // one FBPA fused off: FBP 1 has half the memory, so the board is mixed
        {{"gk208", 0x108, 2, 2, {64, 64, 64, 0}, 64ull << 20, kepler_top(), 0x3}, 128ull << 20, 64ull << 20, 2},
    };
}

uint32_t rd_px(const uint8_t* p, uint32_t bytes) {
    uint32_t v = 0;
    for (uint32_t i = 0; i < bytes; ++i) v |= uint32_t(p[i]) << (i * 8);
    return v;
}
void wr_px(uint8_t* p, uint32_t bytes, uint32_t v) {
    for (uint32_t i = 0; i < bytes; ++i) p[i] = uint8_t(v >> (i * 8));
}

void check_vm(sim::Gpu& g, fb::kep::Device& d, const Case& c) {
    using namespace fb::kep;
    const uint64_t inst = d.chans[0].inst.vram;
    struct { uint64_t va, phys; uint32_t kind; } probes[] = {
        {kVmBase, 0, kKindPitch},
        {kVmBase + c.lower - (2ull << 20), c.lower - (2ull << 20), kKindPitch},
        {kVmBlBase + 0x123400, 0x123400, kKindBlColor},
        {kVmZ16Base + d.bar1_size - 4, d.bar1_size - 4, kKindZ16},
        {kVmZ24Base, 0, kKindZ24S8},
        {kVmZ32FBase + 0x20000, 0x20000, kKindZ32F},
        {kVmZ32S8Base + 0x40000, 0x40000, kKindZ32S8},
    };
    for (const auto& p : probes) {
        const sim::Xlat x = g.walk(inst, p.va);
        CHECK(x.ok && x.phys == p.phys && x.kind == p.kind, "%s va 0x%llx: %s phys 0x%llx kind 0x%x", c.cfg.name,
              (unsigned long long)p.va, x.why, (unsigned long long)x.phys, x.kind);
    }
    if (c.upper) {
        const uint64_t ub = g.upper_base, end = ub + c.upper - 4;
        const sim::Xlat x = g.walk(inst, kVmBase + end);
        CHECK(x.ok && x.phys == end, "%s upper vram not mapped: %s", c.cfg.name, x.why);
        uint64_t total = 0, largest = 0;
        uint32_t spans = 0;
        d.gpu_heap.free_stats(total, largest, spans);
        CHECK(spans >= 2 && total > c.upper - (2ull << 20), "%s upper vram not in the heap (%u spans)", c.cfg.name, spans);
    }
    const sim::Xlat beyond = g.walk(inst, kVmBlBase + d.bar1_size);
    CHECK(!beyond.ok, "%s block-linear alias reaches past BAR1", c.cfg.name);
}

void check_fifo(sim::Gpu& g, fb::kep::Device& d, const Case& c) {
    CHECK(g.reg(0x000204) == c.cfg.pbdmas, "%s pbdma mask 0x%x", c.cfg.name, g.reg(0x000204));
    CHECK(g.runlists.size() == 1 && g.runlists.begin()->first != 0 && g.runlists.begin()->second.size() == 1,
          "%s runlists: want the CE channel alone off the GR runlist", c.cfg.name);
    for (uint32_t i = 0; i < 32; ++i) {
        if (!(c.cfg.pbdmas & (1u << i))) continue;
        const uint32_t to = g.reg(0x04012c + i * 0x2000);
        CHECK(to == (c.cfg.chipset >= 0x106 ? 0x000f4240u : 0u), "%s pbdma %u timeout 0x%x", c.cfg.name, i, to);
    }
    CHECK(d.ce_chan == 0 && d.chans.size() == 1, "%s ce channel", c.cfg.name);
    CHECK(g.mthd_count["NVA06F_SET_OBJECT"] == 1, "%s SET_OBJECT count", c.cfg.name);
    CHECK(g.mthd_count["NVA06F_SEMAPHORED"] >= 1, "%s no fence", c.cfg.name);
}

void check_ltc(sim::Gpu& g, const Case& c) {
    CHECK(g.reg(0x17e8d8) == c.ltc_nr && g.reg(0x17e000) == c.ltc_nr, "%s ltc count %u/%u", c.cfg.name,
          g.reg(0x17e8d8), g.reg(0x17e000));
    CHECK(g.reg(0x17e8d4) != 0 && (g.reg(0x17e8c0) & 2) && !(g.reg(0x100c80) & 1), "%s ltc tag base / big pages",
          c.cfg.name);
}

// Random fills and copies through the hooks against a CPU reference of the same surface.
void check_2d(sim::Gpu& g, fb::FbDev* fb, const Case& c, uint32_t seed) {
    using fb::Area;
    std::mt19937 rng(seed);
    constexpr uint64_t kOff = 1 << 20;
    constexpr uint32_t kPitch = 4096, kRows = 96;
    uint8_t* vram = g.lower.data() + kOff;
    std::vector<uint8_t> ref(vram, vram + uint64_t{kPitch} * kRows);
    const uint32_t launches = g.launches;
    for (int it = 0; it < 120; ++it) {
        const uint32_t bytes = 1u << (rng() % 3);
        const uint32_t maxw = kPitch / bytes;
        const uint32_t w = 1 + rng() % 200, h = 1 + rng() % 40;
        uint32_t x = rng() % (maxw - w), y = rng() % (kRows - h);
        if (rng() % 2) {
            const uint32_t px = rng() & (bytes == 4 ? ~0u : (1u << (bytes * 8)) - 1);
            CHECK(fb->hw_fill_area(fb, Area{kOff, kPitch, x, y}, w, h, bytes, px), "%s fill refused", c.cfg.name);
            for (uint32_t r = 0; r < h; ++r)
                for (uint32_t i = 0; i < w; ++i) wr_px(&ref[(y + r) * kPitch + (x + i) * bytes], bytes, px);
        } else {
            // overlapping moves in the same surface half of the time
            uint32_t sx = rng() % (maxw - w), sy = rng() % (kRows - h);
            if (rng() % 2) {
                sx = std::min<uint32_t>(maxw - w - 1, x + rng() % 9);
                sy = std::min<uint32_t>(kRows - h - 1, y + rng() % 5);
                if (rng() % 2) std::swap(sx, x), std::swap(sy, y);
            }
            CHECK(fb->hw_copy_area(fb, Area{kOff, kPitch, x, y}, Area{kOff, kPitch, sx, sy}, w, h, bytes),
                  "%s copy refused", c.cfg.name);
            std::vector<uint8_t> tmp(uint64_t{w} * bytes * h);
            for (uint32_t r = 0; r < h; ++r)
                std::memcpy(&tmp[uint64_t{r} * w * bytes], &ref[(sy + r) * kPitch + sx * bytes], w * bytes);
            for (uint32_t r = 0; r < h; ++r)
                std::memcpy(&ref[(y + r) * kPitch + x * bytes], &tmp[uint64_t{r} * w * bytes], w * bytes);
        }
        if (it % 7 == 0) fb->hw_wait_idle(fb);
    }
    fb->hw_wait_idle(fb);
    size_t bad = 0, first = 0;
    for (size_t i = 0; i < ref.size(); ++i)
        if (ref[i] != vram[i] && !bad++) first = i;
    CHECK(!bad, "%s 2d: %zu bytes differ, first at row %zu byte %zu", c.cfg.name, bad, first / kPitch, first % kPitch);
    CHECK(g.launches > launches, "%s no copy launched", c.cfg.name);
    // 32-bit wrappers and rejected rectangles
    CHECK(fb->hw_fill_rect(fb, kOff, kPitch / 4, 3, 4, 5, 6, 0x00a1b2c3), "%s fill_rect", c.cfg.name);
    fb->hw_wait_idle(fb);
    CHECK(rd_px(vram + 4 * kPitch + 12, 4) == 0x00a1b2c3, "%s fill_rect pixel", c.cfg.name);
    CHECK(!fb->hw_fill_area(fb, Area{kOff, kPitch, kPitch / 4 - 2, 0}, 4, 1, 4, 0), "%s fill past the row taken",
          c.cfg.name);
    CHECK(!fb->hw_copy_area(fb, Area{fb->vram_bytes - 64, 4096, 0, 0}, Area{0, 4096, 0, 0}, 64, 2, 4),
          "%s copy past the BO range taken", c.cfg.name);
}

uint32_t g_resets = 0, g_reset_engine = ~0u;

void check_lost(sim::Gpu& g, fb::FbDev* fb, const Case& c) {
    g_resets = 0, g_reset_engine = ~0u;
    fb->gpu_reset = [](fb::FbDev*, const fb::GpuReset& r) {
        ++g_resets;
        g_reset_engine = r.engine;
    };
    g.stalled = true;
    CHECK(fb->hw_fill_area(fb, fb::Area{1 << 20, 4096, 0, 0}, 16, 16, 4, 1), "%s fill before the stall", c.cfg.name);
    fb->hw_wait_idle(fb);
    CHECK(fb->hw_lost && g_resets == 1 && g_reset_engine == 0, "%s lost: hw_lost %d resets %u", c.cfg.name,
          fb->hw_lost, g_resets);
    CHECK(!fb->hw_fill_area && !fb->hw_copy_area && !fb->hw_2d_accel, "%s hooks kept after loss", c.cfg.name);
    CHECK(g.reg(0x800004) & 0x800, "%s channel not disabled", c.cfg.name);
}

void run_case(const Case& c, uint32_t seed) {
    sim::Gpu g(c.cfg);
    g_sim = &g;
    abi::PciDevInfo p{};
    p.vendor = abi::kPciVendNvidia;
    p.bar[0].flags = p.bar[1].flags = abi::kPciBarMapped;
    p.bar[0].size = p.bar[0].map_size = 16u << 20;
    p.bar[0].va = 0x10000;
    p.bar[1].size = p.bar[1].map_size = c.cfg.bar1;
    p.bar[1].va = reinterpret_cast<uintptr_t>(g.lower.data());
    p.fb_boot_bar = 1;
    p.fb_boot_off = 0;
    p.fb_boot_width = 1024, p.fb_boot_height = 768, p.fb_boot_pitch = 4096, p.fb_boot_bpp = 32;
    abi::IoRing ring{};
    fb::FbDev* fb = fb::probe_nv_kepler_pci(ring, p);
    CHECK(fb && fb->hw_info && !std::strncmp(fb->hw_info, "ok", 2), "%s probe: %s", c.cfg.name,
          fb && fb->hw_info ? fb->hw_info : "none");
    if (!fb || !fb->hw_fill_area) return;
    auto& d = fb::kep::dev(fb);
    CHECK(d.vram_size == c.lower, "%s vram 0x%llx", c.cfg.name, (unsigned long long)d.vram_size);
    CHECK(d.chip && d.chip->chipset == c.cfg.chipset, "%s chip", c.cfg.name);
    CHECK(g.bar1_vm && g.bar1_identity, "%s bar1 identity", c.cfg.name);
    CHECK(g.invalidates > 0, "%s no tlb invalidate", c.cfg.name);
    check_ltc(g, c);
    check_vm(g, d, c);
    check_fifo(g, d, c);
    check_2d(g, fb, c, seed);
    for (const auto& e : g.errors) CHECK(false, "%s sim: %s", c.cfg.name, e.c_str());
    g.errors.clear();
    check_lost(g, fb, c);
    std::printf("%-7s vram %4llu MiB + %3llu MiB, %u copy launches, %zu sim errors\n", c.cfg.name,
                (unsigned long long)(c.lower >> 20), (unsigned long long)(c.upper >> 20), g.launches, g.errors.size());
}

void check_class_constants() {
    sim::Config cfg{"hdr", 0x0e4, 1, 1, {64}, 32ull << 20, {}, 1};
    sim::Gpu g(cfg);
    CHECK(g.copy.value("NVA0B5_LAUNCH_DMA") == 0x300 && g.copy.value("NVA0B5_SET_REMAP_CONST_A") == 0x700 &&
              g.copy.value("NVA0B5_OFFSET_IN_UPPER") == 0x400 && g.copy.value("NVA0B5_LINE_LENGTH_IN") == 0x418,
          "copy engine method offsets differ from cla0b5.h");
    CHECK(g.host.value("NVA06F_SEMAPHOREA") == 0x10 && g.host.value("NVA06F_SET_OBJECT") == 0,
          "host method offsets differ from cla06f.h");
    CHECK(fb::nv::pb_hdr(fb::nv::kPbIncr, 0, 0x10, 4) >> 29 == g.host.value("NVA06F_DMA_SEC_OP_INC_METHOD"),
          "increasing method header");
}

} // namespace

namespace fb::nv {
uint32_t sim_rd(uint32_t reg) { return g_sim->mmio_rd(reg); }
void sim_wr(uint32_t reg, uint32_t v) { g_sim->mmio_wr(reg, v); }
void sim_log(const char* msg, size_t len) {
    if (std::getenv("KEP_LOG")) std::fwrite(msg, 1, len, stderr);
}
} // namespace fb::nv

namespace usr {
void* malloc(size_t n) { return std::malloc(n); }
void free(void* p) { std::free(p); }
} // namespace usr

int main(int argc, char** argv) {
    const uint32_t seed = argc > 1 ? uint32_t(std::strtoul(argv[1], nullptr, 0)) : 1;
    check_class_constants();
    for (const Case& c : cases()) run_case(c, seed);
    std::printf("%d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
