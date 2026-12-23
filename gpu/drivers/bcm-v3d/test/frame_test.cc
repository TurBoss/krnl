// Host tests of the V3D frame layout and its binning and rendering control lists
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/bcm-v3d/cl_decode.h"
#include "drivers/bcm-v3d/frame.h"
#include <cstdio>
#include <cstdlib>
#include <vector>

namespace usr {
void* malloc(size_t n) { return ::malloc(n); }
void free(void* p) { ::free(p); }
void* realloc(void* p, size_t n) { return ::realloc(p, n); }
} // namespace usr

using namespace fb::v3d;

static int g_fail = 0;
#define CHECK(c)                                                                 \
    do {                                                                         \
        if (!(c)) ++g_fail, std::fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); \
    } while (0)

static bool size_is(TileSize t, uint32_t w, uint32_t h) { return t.w == w && t.h == h; }

static void test_tile_size() {
    CHECK(size_is(choose_tile_size(42, 1, cl::kBpp32, 4, false, false), 64, 64));
    CHECK(size_is(choose_tile_size(42, 2, cl::kBpp32, 8, false, false), 64, 32));
    CHECK(size_is(choose_tile_size(42, 1, cl::kBpp32, 4, true, false), 32, 32));
    CHECK(size_is(choose_tile_size(42, 1, cl::kBpp64, 8, false, true), 32, 32));
    CHECK(size_is(choose_tile_size(42, 4, cl::kBpp128, 64, true, false), 8, 8));
    CHECK(size_is(choose_tile_size(42, 8, cl::kBpp128, 128, true, false), 8, 8)); // clamped to the smallest
    CHECK(size_is(choose_tile_size(71, 1, 0, 4, false, false), 64, 64));
    CHECK(size_is(choose_tile_size(71, 1, 0, 4, false, true), 64, 32));
    CHECK(size_is(choose_tile_size(71, 1, 0, 16, false, false), 64, 32)); // 32 KiB colour: depth in the aux buffer
    CHECK(size_is(choose_tile_size(71, 8, 0, 128, true, false), 8, 8));
}

static void test_supertiles() {
    for (uint32_t x = 1; x <= 300; x += 7)
        for (uint32_t y = 1; y <= 300; y += 5) {
            const cl::SupertileCfg c = supertiles(x, y);
            CHECK(c.frame_st_w < kMaxSupertiles && c.frame_st_h < kMaxSupertiles);
            CHECK(c.frame_st_w * c.frame_st_h <= kMaxSupertiles);
            CHECK(c.frame_st_w * c.st_w >= x && (c.frame_st_w - 1) * c.st_w < x);
            CHECK(c.frame_st_h * c.st_h >= y && (c.frame_st_h - 1) * c.st_h < y);
        }
    const cl::SupertileCfg one = supertiles(1, 1);
    CHECK(one.st_w == 1 && one.st_h == 1 && one.frame_st_w == 1 && one.frame_st_h == 1);
}

static void test_bin_memory() {
    const BinMemory m = bin_memory(1, 1, 1, 1);
    CHECK(m.tile_alloc == 16384 && m.tile_state == 256);
    const BinMemory big = bin_memory(2, 30, 17, 10000);
    CHECK(big.tile_alloc == ((2u * 30 * 17 * 128 + 4095) & ~4095u) + 8192 + 512 * 1024);
    CHECK(big.tile_state == 2u * 30 * 17 * 256);
}

static std::vector<uint8_t> ops(uint32_t ver, const cl::Writer& w, bool& ok) {
    std::vector<uint8_t> v;
    ok = true;
    for (uint32_t at = 0; at < w.used();) {
        const uint8_t op = w.data()[at];
        const uint32_t n = cl::length(ver, op);
        if (!n || at + n > w.used()) return ok = false, v;
        v.push_back(op), at += n;
    }
    return v;
}

// GPU memory of the tests: the lists at 0x100000, targets and binner memory up to 0x800000
struct Gpu {
    const uint8_t* lists;
    static bool mapped(void*, uint32_t addr, uint32_t bytes, bool) { return addr >= 0x100000 && addr + bytes <= 0x800000; }
    static const uint8_t* read(void* ctx, uint32_t addr, uint32_t* avail) {
        const Gpu& g = *static_cast<Gpu*>(ctx);
        if (addr < 0x100000 || addr >= 0x110000) return nullptr;
        *avail = 0x110000 - addr;
        return g.lists + (addr - 0x100000);
    }
};

static void validate(uint32_t ver, const cl::Writer& bin, const cl::Writer& render, const uint8_t* mem) {
    Gpu g{mem};
    cl::Memory m{&g, Gpu::mapped, Gpu::read};
    cl::Report r;
    const cl::List b{bin.data(), bin.start(), bin.used()}, rl{render.data(), render.start(), render.used()};
    const bool ok = cl::validate_job(ver, b, rl, m, r);
    CHECK(ok && r.errors == 0 && r.warnings == 0);
    for (uint32_t i = 0; i < r.issues.size(); ++i) {
        char line[256];
        cl::format(r.issues[i], line, sizeof(line));
        std::fprintf(stderr, "  v%u: %s\n", ver, line);
    }
}

struct Lists {
    std::vector<uint8_t> mem = std::vector<uint8_t>(64 * 1024);
    cl::Writer bcl{mem.data(), 0x100000, 4096}, rcl{mem.data() + 4096, 0x101000, 16384},
        tiles{mem.data() + 20480, 0x105000, 4096};
};

static void test_clear_frame(uint32_t ver) {
    Attachment c;
    c.io.buffer = cl::kRt0, c.io.image_format = 27, c.io.height_in_ub_or_stride = 256, c.io.addr = 0x200000;
    c.rt.bpp = cl::kBpp32, c.rt.type = ver >= 71 ? 8 : 2, c.rt.clear[0] = 0xff3366ccu;
    c.store = c.clear = true;
    Frame f;
    f.width = f.height = 64, f.rts = 1, f.color = &c, f.draw_x1 = f.draw_y1 = 64;
    f.tile_alloc = 0x300000;
    const FrameLayout l = frame_layout(ver, f);
    CHECK(l.tiles_x == 1 && l.tiles_y == 1);
    Lists s;
    CHECK(bcl_begin(s.bcl, ver, f, l) && bcl_end(s.bcl, ver));
    CHECK(rcl(s.rcl, s.tiles, ver, f, l));
    validate(ver, s.bcl, s.rcl, s.mem.data());
    bool ok = false;
    const std::vector<uint8_t> bin = ops(ver, s.bcl, ok);
    CHECK(ok && bin == (std::vector<uint8_t>{cl::kNumberOfLayers, cl::kTileBinningModeCfg, cl::kFlushVcdCache,
                                             cl::kOcclusionQueryCounter, cl::kStartTileBinning, cl::kFlush}));
    std::vector<uint8_t> want{cl::kTileRenderingModeCfg, cl::kTileRenderingModeCfg};
    if (ver < 71) want.push_back(cl::kTileRenderingModeCfg);
    for (uint8_t op : {cl::kTileRenderingModeCfg, cl::kTileListInitialBlockSize, cl::kMulticoreTileListBase,
                       cl::kMulticoreSupertileCfg, cl::kTileCoordinates, cl::kEndOfLoads, cl::kStoreTileBufferGeneral,
                       cl::kClearTileBuffers, cl::kEndOfTileMarker, cl::kTileCoordinates, cl::kEndOfLoads,
                       cl::kStoreTileBufferGeneral, cl::kEndOfTileMarker, cl::kFlushVcdCache, cl::kGenericTileList,
                       cl::kSupertileCoords, cl::kEndOfRendering})
        want.push_back(op);
    CHECK(ok && ops(ver, s.rcl, ok) == want && ok);
    CHECK(ops(ver, s.tiles, ok) ==
              (std::vector<uint8_t>{cl::kTileCoordinatesImplicit, cl::kEndOfLoads, cl::kPrimListFormat, cl::kSetInstanceId,
                                    cl::kBranchImplicitTile, cl::kStoreTileBufferGeneral, cl::kClearTileBuffers,
                                    cl::kEndOfTileMarker, cl::kReturn}) && ok);
    // Binning mode: 64x64 stored minus one, initial block 128 bytes
    const cl::Bits b{s.mem.data() + 1 + 2};
    CHECK(b.get(32, 16) == 63 && b.get(48, 16) == 63 && b.get(2, 2) == kInitialBlockEnum);
    // The generic tile list packet points at the per-tile list
    const uint8_t* rp = s.mem.data() + 4096;
    uint32_t at = 0;
    while (rp[at] != cl::kGenericTileList) at += cl::length(ver, rp[at]);
    const cl::Bits g{const_cast<uint8_t*>(rp + at + 1)};
    CHECK(g.get(0, 32) == 0x105000 && g.get(32, 32) == s.tiles.here());
    // The store writes the colour buffer as RGBA8 raster with its stride
    const uint8_t* tp = s.mem.data() + 20480;
    at = 0;
    while (tp[at] != cl::kStoreTileBufferGeneral) at += cl::length(ver, tp[at]);
    const cl::Bits st{const_cast<uint8_t*>(tp + at + 1)};
    CHECK(st.get(0, 4) == cl::kRt0 && st.get(12, 6) == 27 && st.get(28, 20) == 256 && st.get(64, 32) == 0x200000);
}

static void test_no_color(uint32_t ver) {
    Frame f;
    f.width = 1920, f.height = 1080, f.draw_x1 = 1920, f.draw_y1 = 1080;
    const FrameLayout l = frame_layout(ver, f);
    f.tile_alloc = 0x300000;
    Lists s;
    CHECK(bcl_begin(s.bcl, ver, f, l) && bcl_end(s.bcl, ver));
    CHECK(rcl(s.rcl, s.tiles, ver, f, l));
    validate(ver, s.bcl, s.rcl, s.mem.data());
    bool ok = false;
    const std::vector<uint8_t> r = ops(ver, s.rcl, ok);
    CHECK(ok);
    if (ver >= 71) {
        CHECK(r.size() > 1 && r[1] == cl::kTileRenderingModeCfg);
        const cl::Bits p{s.mem.data() + 4096 + 9 + 1};
        CHECK(p.get(0, 3) == 2 && p.get(18, 7) == 0); // render target part 1, stride one: unused
    }
    // Every supertile of the frame is listed once
    const cl::SupertileCfg st = supertiles(l.tiles_x, l.tiles_y);
    uint32_t coords = 0;
    for (uint8_t op : r) coords += op == cl::kSupertileCoords;
    CHECK(coords == st.frame_st_w * st.frame_st_h);
}

static void test_overflow() {
    std::vector<uint8_t> mem(64);
    cl::Writer w(mem.data(), 0x1000, 12);
    Attachment c;
    c.store = true;
    Frame f;
    f.width = f.height = 64, f.rts = 1, f.color = &c;
    CHECK(!bcl_begin(w, 42, f, frame_layout(42, f)));
    CHECK(w.used() <= 12 && !w.ok());
}

int main() {
    test_tile_size();
    test_supertiles();
    test_bin_memory();
    for (uint32_t ver : {42u, 71u}) test_clear_frame(ver), test_no_color(ver);
    test_overflow();
    if (g_fail) return std::fprintf(stderr, "frame_test: %d failures\n", g_fail), 1;
    std::printf("frame_test: all passed\n");
    return 0;
}
