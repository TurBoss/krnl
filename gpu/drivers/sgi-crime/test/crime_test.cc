// Host test of the CRIME driver against a model of the O2 graphics: PLL and timing words, the off/on sequence, tile
// list frames as the GBE scans them, DDC, modes, cursor glyphs, engine reset and lockup recovery
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/sgi-crime/driver.cc"
#include "drivers/sgi-crime/crime_display.cc"
#include "drivers/sgi-crime/test/emu.h"

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <vector>

namespace i2c {
void udelay(uint32_t) {}
} // namespace i2c
namespace usr { // the allocator of mode.cc and gpu::Vec
void* malloc(size_t n) { return ::malloc(n); }
void free(void* p) { ::free(p); }
void init_heap(abi::IoRing*) {}
} // namespace usr

static emu::Card g_emu;

namespace fb::crime {
uint32_t r32(uintptr_t, uint32_t off) { return g_emu.r32(off); }
void w32(uintptr_t, uint32_t off, uint32_t v) { g_emu.w32(off, v); }
void w64(uintptr_t, uint32_t off, uint64_t v) { g_emu.w64(off, v); }
} // namespace fb::crime

namespace {

namespace C = fb::crime;
using C::g_crime;

int g_fails = 0, g_checks = 0;
std::string g_where;
std::mt19937 g_rng(1);

void check(bool ok, const char* fmt, ...) {
    ++g_checks;
    if (ok) return;
    ++g_fails;
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "FAIL: ");
    vfprintf(stderr, fmt, ap);
    fprintf(stderr, "\n");
    va_end(ap);
}

constexpr uint64_t kPoolBytes = 16ull << 20;
std::vector<uint8_t> g_pool;
uint32_t g_resets_seen = 0;

std::vector<uint8_t> edid_1024x768() {
    std::vector<uint8_t> e(128);
    const uint8_t head[] = {0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00, 0x38, 0xa3, 0x01, 0x00, 0, 0, 0, 0, 1, 20, 1, 3, 0x0e, 30, 23, 0x78, 0x0a};
    memcpy(e.data(), head, sizeof(head));
    const uint8_t dtd[18] = {0x64, 0x19, 0x00, 0x40, 0x41, 0x00, 0x26, 0x30, 0x18, 0x88, 0x36, 0x00, 0x2c, 0x01, 0x11, 0x00, 0x00, 0x18};
    memcpy(&e[54], dtd, sizeof(dtd));
    for (int i = 72; i < 126; i += 18) e[i + 3] = 0x10;
    uint8_t sum = 0;
    for (int i = 0; i < 127; ++i) sum = static_cast<uint8_t>(sum + e[i]);
    e[127] = static_cast<uint8_t>(-sum);
    return e;
}

// The pool's 64 KiB tiles at shuffled device addresses below 512 MiB
void pool_tiles(C::CrimeDev& d) {
    const uint32_t n = static_cast<uint32_t>(kPoolBytes >> C::kTileShift);
    std::vector<uint32_t> ids(C::kTileIdMask + 1);
    for (uint32_t i = 0; i < ids.size(); ++i) ids[i] = i;
    std::shuffle(ids.begin() + 1, ids.end(), g_rng);
    (void)d.tile_dev.resize(n);
    for (uint32_t t = 0; t < n; ++t) {
        d.tile_dev[t] = ids[t + 1] << C::kTileShift;
        g_emu.map_tile(d.tile_dev[t], g_pool.data() + (size_t{t} << C::kTileShift));
    }
}

bool open_card(const std::vector<uint8_t>& edid, uint32_t revision = 2, bool flat = false) {
    g_emu = emu::Card{};
    g_emu.revision = revision;
    g_emu.error = [](const std::string& s) { check(false, "model: %s (%s)", s.c_str(), g_where.c_str()); };
    g_emu.ddc.edid = edid;
    g_emu.reset_gbe();
    g_pool.assign(kPoolBytes, 0xa5);
    C::CrimeDev& d = g_crime;
    d = C::CrimeDev{};
    d.mmio = 0x10000000, d.flat_panel = flat;
    pool_tiles(d);
    d.pool_bytes = kPoolBytes;
    d.base.pixels = reinterpret_cast<volatile uint32_t*>(g_pool.data());
    d.base.gpu_reset = [](fb::FbDev*, const fb::GpuReset&) { ++g_resets_seen; };
    return C::setup(&d);
}

uint32_t logged(uint32_t off) {
    uint32_t n = 0;
    for (const auto& w : g_emu.gbe_log) n += w.first == off;
    return n;
}

void test_pll() {
    C::Timing t;
    check(C::gbe_pll(2, 15385, t) == 15384 && t.pll_m == 130 && t.pll_n == 27 && t.pll_p == 1, "PLL 65 MHz, 27 MHz crystal: m %u n %u p %u", t.pll_m, t.pll_n, t.pll_p);
    check(C::gbe_pll(0, 15385, t) == 15384 && t.pll_m == 13 && t.pll_n == 2 && t.pll_p == 1, "PLL 65 MHz, 20 MHz crystal: m %u n %u p %u", t.pll_m, t.pll_n, t.pll_p);
    check(C::gbe_pll(2, 9353, t) == 9352 && t.pll_m == 99 && t.pll_n == 25 && t.pll_p == 0, "PLL of the 1600SW: m %u n %u p %u", t.pll_m, t.pll_n, t.pll_p);
}

void test_setup() {
    g_where = "setup";
    check(open_card(edid_1024x768()), "setup with EDID");
    C::CrimeDev& d = g_crime;
    fb::FbDev& b = d.base;
    check(b.edid_len == 128 && !memcmp(b.edid_data, g_emu.ddc.edid.data(), 128), "EDID through DDC on GBE + 8: %u bytes", static_cast<uint32_t>(b.edid_len));
    check(b.width == 1024 && b.height == 768 && b.pitch == 4096 && b.bpp == 32 && b.fmt == abi::Fmt2d::kXbgr8888, "mode %ux%u pitch %u", b.width, b.height, b.pitch);
    check(b.vram_bytes == kPoolBytes - 2 * C::kTileBytes && b.fb_bytes == 4096u * 768, "pool %zu, screen %zu", b.vram_bytes, b.fb_bytes);
    check(logged(C::kGbeCtrlStat) == 1 && g_emu.g(C::kGbeCtrlStat) == C::kGbeCtrlStatReset, "dot clock PLL on (gbe_reset)");
    // gbefb's timing words of 1024x768 at 65 MHz (1048/1184/1344, 771/777/806)
    struct W {
        uint32_t off, v;
    } const ws[] = {
        {C::kGbeDotClock, C::dotclk(129, 26, 1) | C::kDotClkRun},
        {C::kGbeVtXyMax, 806u << 12 | 1344},
        {C::kGbeVtVsync, C::on_off(772, 778)},
        {C::kGbeVtHsync, C::on_off(1049, 1185)},
        {C::kGbeVtVblank, C::on_off(768, 806)},
        {C::kGbeVtHblank, C::on_off(1019, 1341)},
        {C::kGbeVtVcmap, C::on_off(768, 806)},
        {C::kGbeVtHcmap, C::on_off(1024, 1344)},
        {C::kGbeDidStartXy, C::on_off(0xfd9, 1324)},
        {C::kGbeCrsStartXy, C::on_off(0xfda, 1290)},
        {C::kGbeVcStartXy, C::on_off(0xfd9, 1340)},
        {C::kGbeVtHpixen, C::on_off(1325, 1003)},
        {C::kGbeVtVpixen, C::on_off(806, 768)},
        {C::kGbeVtFlags, C::kVtFlagsSyncLow},
        {C::kGbeFrmSizeTile, C::frm_size_tile(1, 0, C::kFrmDepth32)},
        {C::kGbeFrmSizePixel, C::frm_size_pixel(1024 * 768 * 4 / 512)},
        {C::kGbeVtIntr01, 0xffffffffu},
        {C::kGbeCrsCtl, 0},
    };
    for (const W& w : ws) check(g_emu.g(w.off) == w.v, "GBE %05x = %08x, not %08x", w.off, g_emu.g(w.off), w.v);
    bool wids = true;
    for (uint32_t i = 0; i < 32; ++i) wids &= g_emu.g(C::kGbeModeRegs + 4 * i) == (C::kCmodeRgb8 << 2 | 3);
    check(wids, "all 32 WIDs RGB8, both buffers");
    check(!(g_emu.g(C::kGbeVtXy) & C::kVtXyFreeze) && (g_emu.g(C::kGbeFrmControl) & C::kFrmDmaEnable) && g_emu.g(C::kGbeFrmInhwctrl) == g_emu.g(C::kGbeFrmControl),
          "display running: vt_xy %08x frm_control %08x", g_emu.g(C::kGbeVtXy), g_emu.g(C::kGbeFrmControl));
    bool gamma = true;
    for (uint32_t i = 0; i < 256; ++i) gamma &= g_emu.g(C::kGbeGmap + 4 * i) == (i << 24 | i << 16 | i << 8);
    check(gamma && g_emu.cmap_writes == 256, "gamma ramp, colour map of %u entries", g_emu.cmap_writes);
    // the off sequence before the timing: DMA off, freeze, dot clock off, FIFO reset; the dot clock runs again after
    size_t freeze = 0, dot = 0, run = 0, timing = 0;
    for (size_t i = 0; i < g_emu.gbe_log.size(); ++i) {
        const auto& w = g_emu.gbe_log[i];
        if (w.first == C::kGbeVtXy && w.second == C::kVtXyFreeze && !freeze) freeze = i + 1;
        if (w.first == C::kGbeDotClock && !(w.second & C::kDotClkRun) && freeze && !dot) dot = i + 1;
        if (w.first == C::kGbeVtXyMax && !timing) timing = i + 1;
        if (w.first == C::kGbeDotClock && (w.second & C::kDotClkRun)) run = i + 1;
    }
    check(freeze && dot > freeze && timing > dot && run > timing, "turn off, timing, turn on order: freeze %zu dot clock %zu timing %zu run %zu", freeze, dot, timing,
          run);
    // the frame the GBE scans is the screen at offset 0
    for (size_t i = 0; i < b.fb_bytes; ++i) g_pool[i] = static_cast<uint8_t>(i * 7 + (i >> 12));
    std::vector<uint8_t> scan;
    check(g_emu.scan(1024, 768, scan) && !memcmp(scan.data(), g_pool.data(), b.fb_bytes), "scanout of the linear screen through the tile list");
    // every TLB entry on the scratch tile
    const uint64_t sid = C::kTlbIdValid | (d.tile_dev[d.scratch_off >> C::kTileShift] >> C::kTileShift);
    bool tlb = true;
    for (uint32_t r = 0; r < 3 * 64 + 28 + 4; ++r) tlb &= g_emu.tlb[r < 192 ? r : r < 220 ? 0x600 / 8 + (r - 192) : 0x6e0 / 8 + (r - 220)] == (sid << 48 | sid << 32 | sid << 16 | sid);
    const uint64_t lin = C::kLinValid | d.tile_dev[d.scratch_off >> C::kTileShift] >> 12;
    for (uint32_t r = 0; r < 32; ++r) tlb &= g_emu.tlb[0x700 / 8 + r] == (lin << 32 | lin);
    check(tlb && g_emu.tlb_syncs >= 1 && g_emu.intf_ctl == C::kIntfCtl && d.re_ok && d.fifo_full == 20, "engine reset: IntfBuf.ctl %08x, scratch TLBs", g_emu.intf_ctl);
}

void test_modes() {
    g_where = "modes";
    open_card(edid_1024x768());
    fb::FbDev& b = g_crime.base;
    gpu::Vec<abi::DrmModeInfo> modes;
    b.hw_get_modes(&b, modes);
    bool cur = false, big = false;
    for (const abi::DrmModeInfo& m : modes) {
        cur |= m.width == 1024 && m.height == 768 && (m.flags & abi::kDrmModeFlagCurrent) && (m.flags & abi::kDrmModeFlagPreferred);
        big |= m.width > 2048 || m.clock_khz > C::kMaxClockKhz;
    }
    check(cur && !big, "modes: 1024x768 current and preferred %d, beyond the GBE %d", cur, big);
    open_card({});
    check(b.width == 1024 && b.height == 768 && !b.edid_len, "without EDID: 1024x768");
    check(b.hw_set_mode(&b, 800, 600, 32) && b.width == 800 && b.pitch == 3200, "800x600x32");
    std::vector<uint8_t> scan;
    for (size_t i = 0; i < b.fb_bytes; ++i) g_pool[i] = static_cast<uint8_t>(i * 13);
    check(g_emu.scan(800, 600, scan) && !memcmp(scan.data(), g_pool.data(), b.fb_bytes), "scanout of 800x600x32");
    check(!b.hw_set_mode(&b, 800, 600, 8), "800x600x8: 937.5 lines of 512 bytes (gbefb)");
    check(!b.hw_set_mode(&b, 1024, 768, 16) && !b.hw_set_mode(&b, 2560, 1600, 32), "depth 16, 2560x1600 refused");
    check(b.hw_set_mode(&b, 1280, 1024, 8) && b.bpp == 8 && b.pitch == 1280 && b.fmt == abi::Fmt2d::kRgb332, "1280x1024x8");
    check(g_emu.g(C::kGbeModeRegs) == (C::kCmodeI8 << 2 | 3) && g_emu.g(C::kGbeCmap + 4 * 0xe3) == fb::rgb332_palette(0xe3) << 8, "8 bpp: I8 WIDs, RGB 3:3:2 map");
}

void test_scanout() {
    g_where = "scanout";
    open_card({});
    C::CrimeDev& d = g_crime;
    fb::FbDev& b = d.base;
    const uint32_t off = 64u << 16;
    for (size_t i = 0; i < b.fb_bytes; ++i) g_pool[off + i] = static_cast<uint8_t>(i * 3 + 1);
    const uint32_t offs = logged(C::kGbeVtXyMax);
    check(b.hw_set_scanout(&b, off, true) && logged(C::kGbeVtXyMax) == offs, "flip to offset %x without a mode set", off);
    std::vector<uint8_t> scan;
    check(g_emu.scan(1024, 768, scan) && !memcmp(scan.data(), g_pool.data() + off, b.fb_bytes), "scanout after the flip");
    check(!b.hw_set_scanout(&b, off + 4096, true) && !b.hw_set_scanout(&b, static_cast<uint32_t>(b.vram_bytes - C::kTileBytes), true), "unaligned or beyond the pool refused");
    // a tiled frame: 8 tile columns of 128 rows, 1000 pixels of which are shown
    C::Frame f;
    const uint32_t toff = 128u << 16, cols = 8, w = 1000, h = 700;
    for (uint32_t t = 0; t < cols * 6; ++t)
        for (uint32_t i = 0; i < C::kTileBytes; ++i) g_pool[toff + (size_t{t} << 16) + i] = static_cast<uint8_t>(t * 31 + i);
    check(C::tiled_frame(&d, toff, cols, w, h, 32, f) && C::frame_show(&d, f, true), "tiled frame");
    check(g_emu.g(C::kGbeFrmSizeTile) == C::frm_size_tile(7, 13, C::kFrmDepth32) && g_emu.g(C::kGbeFrmSizePixel) == C::frm_size_pixel(700), "tiled geometry %08x",
          g_emu.g(C::kGbeFrmSizeTile));
    bool ok = g_emu.scan(w, h, scan);
    for (uint32_t y = 0; ok && y < h; ++y)
        for (uint32_t xb = 0; xb < w * 4; ++xb) ok &= scan[size_t{y} * w * 4 + xb] == g_pool[toff + ((size_t{y / 128} * cols + xb / 512) << 16) + (y % 128) * 512 + xb % 512];
    check(ok, "tiled scanout pixels");
}

void test_cursor() {
    g_where = "cursor";
    open_card({});
    fb::FbDev& b = g_crime.base;
    std::vector<uint32_t> img(64 * 64, 0);
    for (uint32_t y = 0; y < 20; ++y)
        for (uint32_t x = 0; x <= y && x < 16; ++x) img[y * 64 + x] = x == 0 || x == y || y == 19 ? 0xff000000u : 0xffffffffu;
    img[25 * 64 + 25] = 0x40ff0000u; // translucent: transparent
    img[30 * 64 + 31] = 0xc0ff0000u; // a third colour
    check(b.hw_cursor_set(&b, img.data(), 2, 3), "cursor image");
    check(b.hw_cursor_move(&b, 100, 50, true), "cursor shown");
    const uint32_t white = g_emu.g(C::kGbeCrsCmap), black = g_emu.g(C::kGbeCrsCmap + 4), red = g_emu.g(C::kGbeCrsCmap + 8);
    check(white == 0xffffff00u && black == 0 && red == 0xff000000u, "cursor colours by frequency %08x %08x %08x", white, black, red);
    auto code = [](uint32_t x, uint32_t y) { return g_emu.g(C::kGbeCrsGlyph + 4 * ((y * 32 + x) / 16)) >> (30 - 2 * ((y * 32 + x) % 16)) & 3; };
    check(code(0, 0) == 2 && code(1, 5) == 1 && code(5, 5) == 2 && code(6, 5) == 0 && code(25, 25) == 0 && code(31, 30) == 3, "glyph codes");
    check(g_emu.g(C::kGbeCrsPos) == (47u << 16 | 98u) && g_emu.g(C::kGbeCrsCtl) == C::kCrsCtlOn, "position less the hot spot: %08x", g_emu.g(C::kGbeCrsPos));
    check(b.hw_cursor_move(&b, 0, 1, true) && g_emu.g(C::kGbeCrsPos) == (0xffeu << 16 | 0xffeu), "12-bit negative position");
    check(b.hw_cursor_move(&b, 0, 0, false) && g_emu.g(C::kGbeCrsCtl) == 0, "cursor hidden");
    img[40 * 64 + 2] = 0xff00ff00u;
    check(!b.hw_cursor_set(&b, img.data(), 0, 0), "image beyond 32 x 32 stays in software");
}

void test_lockup() {
    g_where = "lockup";
    open_card({});
    C::CrimeDev& d = g_crime;
    const uint32_t resets = g_emu.resets;
    g_resets_seen = 0;
    d.seq = 5;
    g_emu.stuck = true;
    check(!C::re_wait_idle(&d) && g_emu.resets == resets + 1 && g_resets_seen == 1 && d.re_ok && d.done == d.seq, "a busy engine is reset: %u resets", g_emu.resets - resets);
    g_emu.stuck = true;
    check(!C::re_fifo(&d, 30) && g_emu.resets == resets + 2, "FIFO that does not drain");
    check(C::re_fifo(&d, 4) && d.room == 16, "room of 20 entries less 4: %u", d.room);
}

void test_flat_panel() {
    g_where = "flat panel";
    check(open_card({}, 2, true), "1600SW");
    fb::FbDev& b = g_crime.base;
    check(b.width == 1600 && b.height == 1024, "panel mode %ux%u", b.width, b.height);
    check(g_emu.g(C::kGbeFpDe) == C::on_off(0, 1600) && g_emu.g(C::kGbeFpHdrv) == C::on_off(0, 1600) && g_emu.g(C::kGbeFpVdrv) == C::on_off(1, 1025),
          "panel drive words");
    check(g_emu.g(C::kGbeDotClock) == (C::dotclk(98, 24, 0) | C::kDotClkRun), "panel dot clock %08x", g_emu.g(C::kGbeDotClock));
    gpu::Vec<abi::DrmModeInfo> modes;
    b.hw_get_modes(&b, modes);
    check(modes.size() == 1 && modes[0].width == 1600 && modes[0].clock_khz == 106918, "panel mode only");
    check(!b.hw_set_mode(&b, 1280, 1024, 32) && b.hw_set_mode(&b, 1600, 1024, 8), "other sizes refused, 8 bpp on the panel");
}

} // namespace

int main() {
    test_pll();
    test_setup();
    test_modes();
    test_scanout();
    test_cursor();
    test_lockup();
    test_flat_panel();
    printf("crime: %d checks, %d failed\n", g_checks, g_fails);
    return g_fails ? 1 : 0;
}
