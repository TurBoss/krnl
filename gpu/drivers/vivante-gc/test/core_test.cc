// Host test of the Vivante GC core: identification, layouts, MMU, front end ring and resolve engine on the model
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/vivante-gc/cmd.h"
#include "drivers/vivante-gc/hwdb.h"
#include "drivers/vivante-gc/mmu.h"
#include "drivers/vivante-gc/rs.h"
#include "drivers/vivante-gc/tiling.h"
#include "drivers/vivante-gc/test/model.h"
#include <cstdio>
#include <cstdlib>
#include <random>

namespace usr {
void* malloc(size_t n) { return std::malloc(n); }
void free(void* p) { std::free(p); }
} // namespace usr

using namespace fb::viv;

namespace {

uint32_t g_checks = 0, g_fails = 0;
bool g_verbose = false;

void check(bool ok, const char* what, uint64_t a = 0, uint64_t b = 0) {
    ++g_checks;
    if (ok) return;
    if (++g_fails < 40) std::printf("FAIL %s (0x%llx 0x%llx)\n", what, (unsigned long long)a, (unsigned long long)b);
}

// Identification: registers of cores as Linux etnaviv_gpu.c reads them, expected values from its rules
void test_ident() {
    {
        // A GC2000 rev 5108 (not in the hwdb, synthetic feature bits): specs instruction count 0 means 512, two
        // varyings for the position
        IdentRegs r;
        r.identity = 0x20005108, r.model = 0x2000, r.rev = 0x5108, r.feature = 1u | 4u, r.minor[0] = 1u << 10 | 1u << 21;
        r.minor[1] = 0x00800000; // HALTI0
        r.specs[0] = 4 | 7u << 4 | 9u << 8 | 8u << 12 | 4u << 20 | 2u << 25 | 9u << 28;
        r.specs[1] = 0 | 0 << 8 | 0x100u << 16;
        Ident id;
        check(decode_ident(r, id), "GC2000 decodes");
        check(id.model == 0x2000 && id.revision == 0x5108 && !id.from_hwdb, "GC2000 identity", id.model, id.revision);
        check(id.instruction_count == 512, "GC2000 instructions", id.instruction_count);
        check(id.varyings_count == 11, "GC2000 varyings: 12 of HALTI0 less one", id.varyings_count);
        check(id.register_max == 128 && id.thread_count == 512 && id.pixel_pipes == 2, "GC2000 specs", id.register_max,
              id.thread_count);
        check(id.vertex_output_buffer_size == 512 && id.num_constants == 256, "GC2000 buffers", id.num_constants);
        check(id.halti() == 0 && id.mmu_version() == 1 && id.has(Feat::kFastClear), "GC2000 features");
    }
    {
        // i.MX6QP: the GC2000+ is a GC3000
        IdentRegs r;
        r.identity = 0x20000000, r.model = 0x2000, r.rev = 0xffff5450, r.feature = 4;
        Ident id;
        decode_ident(r, id);
        check(id.model == 0x3000 && id.revision == 0x5450, "GC2000+ is a GC3000", id.model, id.revision);
        check(id.instruction_count == 256 && id.num_constants == 168 && id.varyings_count == 8, "GC3000 defaults");
    }
    {
        // GC500 identified by its family
        IdentRegs r;
        r.identity = 0x01000000 | 1u << 12;
        Ident id;
        decode_ident(r, id);
        check(id.model == 0x500 && id.revision == 1 && id.has(Feat::kPipe2d), "GC500 family", id.model, id.revision);
    }
    {
        // GC7000 r6214 from the database with any product id
        IdentRegs r;
        r.identity = 0x70006214, r.model = 0x7000, r.rev = 0x6214, r.product_id = 0x1234, r.feature = 0;
        Ident id;
        decode_ident(r, id);
        check(id.from_hwdb && id.pixel_pipes == 2 && id.thread_count == 1024, "GC7000 r6214 from the hwdb");
        check(id.halti() == 5 && id.has(Feat::kBltEngine) && id.mmu_version() == 2, "GC7000 HALTI5, BLT, MMUv2", id.halti());
        check(id.ts_bits_per_tile() == 4 && id.ts_clear_value() == 0xffffffffu, "GC7000 tile status: 4 bits, DEC400");
        check(id.product_id == 0x1234, "product id of the core kept");
    }
    {
        // Identity registers are read in Linux's order and only where they exist
        std::map<uint32_t, uint32_t> regs = {{0x18, 0x06000019}, {0x20, 0x600}, {0x24, 0x19}, {0x34, 0}};
        std::vector<uint32_t> read;
        read_ident_regs([&](uint32_t reg) { read.push_back(reg); return regs.count(reg) ? regs[reg] : 0u; });
        bool product = false;
        for (uint32_t reg : read) product |= reg == 0xa8 || reg == 0xe8;
        check(!product, "GC600 rev 0x19: no PRODUCT_ID and ECO_ID reads");
    }
}

// Pixel addresses against the model's interleaved bits, and copies in and out
void test_tiling(std::mt19937& rng) {
    const Tiling kinds[] = {Tiling::kLinear, Tiling::kTiled, Tiling::kSuperTiled, Tiling::kMultiTiled, Tiling::kMultiSuperTiled};
    for (Tiling t : kinds)
        for (uint32_t cpp : {2u, 4u, 8u}) {
            Surf s;
            const uint32_t w = 1 + rng() % 300, h = 1 + rng() % 200;
            check(surf_init(s, t, cpp, w, h, 2, true), "surface");
            gcm::Layout l;
            l.tiled = tiled(t), l.super = super(t), l.multi = multi(t), l.stride = s.stride, l.cpp = cpp, l.base1 = s.pipe_off;
            bool same = true;
            for (uint32_t i = 0; i < 2000; ++i) {
                const uint32_t x = rng() % s.padded_w, y = rng() % s.padded_h;
                same &= pixel_offset(s, x, y) == l.addr(x, y) && pixel_offset(s, x, y) + cpp <= s.size;
            }
            check(same, "pixel address of the layout", static_cast<uint64_t>(t), cpp);
            std::vector<uint8_t> img(s.size), in(size_t{w} * h * cpp), out(in.size());
            for (auto& b : in) b = static_cast<uint8_t>(rng());
            surf_copy(s, img.data(), 0, 0, w, h, in.data(), w * cpp, true);
            surf_copy(s, img.data(), 0, 0, w, h, out.data(), w * cpp, false);
            check(in == out, "copy into the layout and back", static_cast<uint64_t>(t), cpp);
        }
    check(ts_bytes(64 * 64 * 4, 2, 1) == 0x100 && ts_bytes(256 * 256 * 4, 4, 2) == 0x800, "tile status sizes");
}

// Table pages for MmuV2 from the model's bus memory
struct Pages {
    gcm::Memory* mem;
    uint64_t next = 0x40000000;
    std::vector<std::vector<uint32_t>> host;
    std::vector<uint64_t> bus;
};

void test_mmu(std::mt19937& rng) {
    // Version 1: a flat table, unmapped pages point to the safe page
    {
        std::vector<uint32_t> t(1024);
        MmuV1 m;
        m.init(t.data(), 0x1000000, 1024, 0x5000);
        const uint64_t pages[3] = {0x12345000, 0x7000, 0xfffff000};
        check(m.map(0x80002000, pages, 3), "v1 map");
        check(!m.map(0x80000000 + 1023 * kPage, pages, 2), "v1 map beyond the table");
        const uint64_t high = uint64_t{1} << 32;
        check(!m.map(0x80000000, &high, 1), "v1 refuses pages above 4 GiB");
        gcm::Gpu g;
        g.regs[0x0400] = 0x1000000;
        g.mem.place(0x1000000, t.data(), t.size() * 4);
        uint64_t bus = 0;
        check(g.translate(0x80003123, bus, false) && bus == 0x7123, "v1 model translation", bus);
        check(m.translate(0x80004000, bus) && bus == 0xfffff000, "v1 driver translation", bus);
        m.unmap(0x80002000, 3 * kPage);
        check(m.translate(0x80003000, bus) && bus == 0x5000, "v1 unmapped page is the safe page", bus);
    }
    // Version 2: random mappings, the model walks the tables in bus memory
    gcm::Gpu g;
    g.mmu_version = 2, g.mmu2_on = true;
    Pages p;
    p.mem = &g.mem;
    MmuV2 m;
    auto alloc = [](void* ctx, TablePage& out) {
        Pages& pg = *static_cast<Pages*>(ctx);
        pg.host.emplace_back(1024, 0);
        pg.bus.push_back(pg.next);
        out = {pg.host.back().data(), pg.next};
        pg.next += kPage;
        return true;
    };
    check(m.init(alloc, &p), "v2 init");
    g.mtlb = static_cast<uint32_t>(m.mtlb_bus());
    std::map<uint64_t, std::pair<uint64_t, bool>> want;
    for (uint32_t i = 0; i < 200; ++i) {
        const uint64_t va = (uint64_t{rng()} % ((uint64_t{1} << 32) - (1u << 20)) + (1u << 20)) & ~uint64_t{kPage - 1};
        const uint32_t n = 1 + rng() % 8;
        if (va + uint64_t{n} * kPage > m.va_limit()) continue;
        std::vector<uint64_t> bus(n);
        for (auto& b : bus) b = (uint64_t{rng()} << 12 | uint64_t{rng() % 0xff} << 32) & 0xfffffff000ull;
        const bool w = rng() & 1;
        check(m.map(va, bus.data(), n, w), "v2 map");
        for (uint32_t k = 0; k < n; ++k) want[va + k * kPage] = {bus[k], w};
    }
    for (size_t i = 0; i < p.host.size(); ++i) g.mem.place(p.bus[i], p.host[i].data(), kPage);
    bool same = true;
    for (auto& [va, bw] : want) {
        uint64_t bus = 0;
        bool w = false;
        same &= g.translate(va + 0x123, bus, false) && bus == bw.first + 0x123;
        same &= m.translate(va, bus, w) && bus == bw.first && w == bw.second;
    }
    check(same && g.errors.empty(), "v2 translations of driver and model agree");
    auto it = want.begin();
    m.unmap(it->first, kPage);
    for (size_t i = 0; i < p.host.size(); ++i) g.mem.place(p.bus[i], p.host[i].data(), kPage);
    uint64_t bus = 0;
    check(!g.translate(it->first, bus, false), "v2 unmapped page faults");
    check(MmuV2::pte(0x12'3456'7000ull, true) == (0x34567000u | 0x12u << 4 | 5u), "v2 entry with 40-bit address");
}

// The driver's memory as the model sees it: host buffers at fixed bus addresses, copied in before the FE runs
struct Region {
    uint64_t bus;
    std::vector<uint32_t> words;
    void sync(gcm::Gpu& g) { g.mem.place(bus, words.data(), words.size() * 4); }
    void back(gcm::Gpu& g) {
        for (size_t i = 0; i < words.size(); ++i) words[i] = g.mem.rd32(bus + i * 4);
    }
};

struct Bench {
    gcm::Gpu g;
    Ident id;
    Region ring{0x10000000, {}}, batch{0x10100000, {}};
    Ring fe;
    uint32_t submits = 0;

    explicit Bench(uint32_t pipes = 1, bool single = false) {
        id.model = 0x2000, id.revision = 0x5108, id.pixel_pipes = pipes;
        id.feat[0] = 1u | 4u, id.feat[1] = 1u << 10 | 1u << 12;
        if (single) id.feat[5] |= 1u << 6;
        g.pixel_pipes = pipes, g.single_buffer = single, g.ts_bits = id.ts_bits_per_tile();
        ring.words.assign(Ring::bytes(false) / 4, 0);
        batch.words.assign(16384, 0);
        fe.init(ring.words.data(), static_cast<uint32_t>(ring.words.size()), static_cast<uint32_t>(ring.bus), 200, false);
        const uint32_t prefetch = fe.start();
        ring.sync(g);
        g.wr(0x0654, static_cast<uint32_t>(ring.bus));
        g.wr(0x0658, 0x10000 | prefetch);
    }
    // Runs commands built by f as one submit; returns the event bits seen
    template <class F> uint32_t submit(F f, MmuFlush flush = {}) {
        Cmds c(batch.words.data(), static_cast<uint32_t>(batch.words.size()) - 2, static_cast<uint32_t>(batch.bus));
        f(c);
        check(!c.full(), "batch fits");
        const uint32_t ev = submits++ % 30;
        check(fe.queue(batch.words.data(), static_cast<uint32_t>(batch.bus), c.words() + 2, ev, true, flush), "ring queue");
        batch.sync(g), ring.sync(g);
        g.kick();
        check(g.idle(), "FE back on its WAIT");
        return g.rd(0x0010);
    }
};

void test_ring() {
    Bench b;
    check(b.g.idle() && b.g.errors.empty(), "idle loop runs");
    for (uint32_t i = 0; i < 200; ++i) {
        const uint32_t ev = b.submit([&](Cmds& c) { c.state(0x1650, 1), c.nop(); }, i % 7 == 0 ? MmuFlush{1, 0} : MmuFlush{});
        check(ev == 1u << (i % 30), "event of each submit", ev, i);
    }
    check(b.g.tlb_flushes == 29, "TLB flushes ahead of submits", b.g.tlb_flushes);
    check(b.g.errors.empty(), "FE errors");
    for (auto& e : b.g.errors) std::printf("  %s\n", e.c_str());
    // A command that does not fit leaves the buffer as it was
    uint32_t w[6] = {};
    Cmds c(w, 6, 0);
    c.state(0x1600, 1);
    const uint32_t v[5] = {};
    c.states(0x1640, v, 5);
    check(c.full() && c.words() == 2, "full buffer", c.words());
    // The MMUv2 configuration loads the master table
    gcm::Gpu g;
    g.mmu_version = 2;
    std::vector<uint32_t> words(64);
    Cmds m(words.data(), 64, 0x20000);
    mmu2_config(m, true, true, 0x123400, 0x5000);
    g.mem.place(0x20000, words.data(), words.size() * 4);
    g.wr(0x0654, 0x20000), g.wr(0x0658, 0x10000 | 8);
    check(g.mtlb == 0x123400 && g.safe == 0x5000 && !g.fe_on && g.errors.empty(), "MMUv2 configuration stream");
}

// Resolves between random layouts on the model, with and without tile status
void test_rs(std::mt19937& rng, uint32_t pipes, bool single) {
    Bench b(pipes, single);
    const Tiling kinds[] = {Tiling::kLinear, Tiling::kTiled, Tiling::kSuperTiled, Tiling::kMultiTiled, Tiling::kMultiSuperTiled};
    uint32_t next = 0x20000000;
    auto image = [&](Tiling t, uint32_t cpp, uint32_t w, uint32_t h, Surf& s, RsImage& ri) {
        surf_init(s, t, cpp, w, h, pipes, true);
        ri = {next, static_cast<uint32_t>(next + s.pipe_off), t, s.stride, rs_raw_format(cpp)};
        next += static_cast<uint32_t>((s.size + 0xffff) & ~0xffffull);
    };
    uint32_t runs = 0;
    for (uint32_t i = 0; i < 60; ++i) {
        const Tiling ts = kinds[rng() % 5], td = kinds[rng() % 5];
        if (pipes < 2 && (multi(ts) || multi(td))) continue;
        const uint32_t cpp = rng() & 1 ? 4 : 2;
        const uint32_t w = 16 * (1 + rng() % 12), h = 8 * (1 + rng() % 12);
        Surf ss, sd;
        RsImage is, id;
        image(ts, cpp, w, h, ss, is), image(td, cpp, w, h, sd, id);
        std::vector<uint8_t> pix(size_t{w} * h * cpp);
        for (auto& p : pix) p = static_cast<uint8_t>(rng());
        std::vector<uint8_t> img(ss.size);
        surf_copy(ss, img.data(), 0, 0, w, h, pix.data(), w * cpp, true);
        b.g.mem.place(is.gpu, img.data(), img.size());
        RsOp op;
        op.src = is, op.dst = id, op.width = w, op.height = h;
        b.submit([&](Cmds& c) { check(rs_emit(c, b.id, op), "rs emit"); });
        std::vector<uint8_t> got(sd.size), back(pix.size());
        for (size_t k = 0; k < got.size(); ++k) got[k] = *b.g.mem.at(id.gpu + k);
        surf_copy(sd, got.data(), 0, 0, w, h, back.data(), w * cpp, false);
        check(back == pix, "resolve between layouts", static_cast<uint64_t>(ts) << 8 | static_cast<uint64_t>(td), w << 16 | h);
        ++runs;
        // A clear of the destination, then a fast clear with a few tiles left in memory, resolved to linear rows
        RsOp clr;
        clr.dst = id, clr.width = w, clr.height = h, clr.clear = true, clr.fill = cpp == 2 ? 0xabcdabcd : 0x89abcdef;
        b.submit([&](Cmds& c) { check(rs_emit(c, b.id, clr), "rs clear"); });
        const uint64_t at = id.gpu + pixel_offset(sd, w - 1, h - 1);
        const uint32_t px = cpp == 2 ? *b.g.mem.at(at) | *b.g.mem.at(at + 1) << 8 : b.g.mem.rd32(at);
        check((px & (cpp == 2 ? 0xffff : 0xffffffff)) == (cpp == 2 ? 0xabcd : 0x89abcdef), "clear value in the image", px);
        if (ts != Tiling::kLinear && !multi(ts)) {
            const uint64_t tsn = ts_bytes(ss.size, b.id.ts_bits_per_tile(), 1);
            const uint32_t status = next;
            next += static_cast<uint32_t>((tsn + 0xffff) & ~0xffffull);
            Surf sl;
            RsImage il;
            image(Tiling::kLinear, cpp, w, h, sl, il);
            const uint32_t keep_x = rng() % w, keep_y = rng() % h;
            const uint64_t tile = pixel_offset(ss, keep_x, keep_y) / 64;
            b.submit([&](Cmds& c) { check(rs_ts_clear(c, b.id, status, tsn), "ts clear"); });
            // The PE wrote one tile: its status says memory
            uint8_t* sb = b.g.mem.at(status + tile / 4);
            *sb = static_cast<uint8_t>(*sb & ~(3u << (tile % 4 * 2)));
            const RsTs st{status, is.gpu, cpp == 2 ? 0x11221122ull : 0x55667788ull};
            RsOp rv;
            rv.src = is, rv.dst = il, rv.width = w, rv.height = h, rv.ts = &st;
            b.submit([&](Cmds& c) { check(rs_emit(c, b.id, rv), "rs resolve"); });
            bool ok = true;
            for (uint32_t y = 0; y < h; ++y)
                for (uint32_t x = 0; x < w; ++x) {
                    const uint64_t o = pixel_offset(sl, x, y);
                    const bool in_mem = pixel_offset(ss, x, y) / 64 == tile;
                    for (uint32_t k = 0; k < cpp; ++k) {
                        const uint8_t want = in_mem ? pix[(size_t{y} * w + x) * cpp + k] : static_cast<uint8_t>(st.clear >> (8 * ((o + k) % 4)));
                        ok &= *b.g.mem.at(il.gpu + o + k) == want;
                    }
                }
            check(ok, "fast clear resolved, one tile from memory", w, h);
        }
    }
    RsOp bad;
    bad.width = 24, bad.height = 8;
    uint32_t w[64];
    Cmds c(w, 64, 0);
    check(!rs_emit(c, b.id, bad), "RS width not a multiple of 16 refused");
    check(b.g.errors.empty() && runs > 10, "RS without model errors", b.g.errors.size(), runs);
    for (auto& e : b.g.errors) std::printf("  %s\n", e.c_str());
    if (g_verbose) std::printf("rs: %u pipes, %u resolves\n", pipes, runs);
}

} // namespace

int main(int argc, char** argv) {
    g_verbose = argc > 1 && argv[1][0] == '-' && argv[1][1] == 'v';
    std::mt19937 rng(12345);
    test_ident();
    test_tiling(rng);
    test_mmu(rng);
    test_ring();
    test_rs(rng, 1, false);
    test_rs(rng, 2, false);
    test_rs(rng, 2, true);
    std::printf("vivante-gc core: %u checks, %u failed\n", g_checks, g_fails);
    return g_fails ? 1 : 0;
}
