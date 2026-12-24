// Host test of the Intel i740 driver against a model of the card: memory sizing, VCLK2 against the X driver's
// floating point synthesizer, watermarks, mode setting, scanout, cursor, DDC, the blitter at every depth, and the 3D
// engine: the batches it writes drive the model, whose pictures are compared with the software pipe's
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#define main fixed_main
#include "gpu-srv/test/fixed_test.cc"
#undef main
#include "drivers/intel-i740/driver.cc"
#include "drivers/intel-i740/i740_display.cc"
#include "drivers/intel-i740/i740_2d.cc"
#include "drivers/intel-i740/i740_3d.cc"
#include "drivers/intel-i740/test/emu.h"
#include "drivers/common/test/fixed_driver.h"
#include <algorithm>
#include <cstdlib>
#include <memory>

static emu::I740 g_emu;

namespace {

// Host memory for the driver's system pages and the GART that maps them into the aperture
struct HostPages {
    std::unique_ptr<uint8_t[]> mem;
    uint32_t pages = 0;
};
std::map<uint32_t, HostPages> g_host;
uint32_t g_handles = 0;
constexpr uint64_t kAperBus = 0xe0000000u, kAperBytes = 32u << 20;
struct Entry {
    uint32_t handle = 0, page = 0;
};
std::vector<Entry> g_gtt(kAperBytes / fb::i740::kPage);
uint64_t g_binds = 0, g_unbinds = 0;
bool g_no_gart = false, g_no_pages = false;
uint64_t g_closes = 0;

uint8_t* agp_host(uint64_t bus, uint32_t n) {
    const uint64_t page = fb::i740::kPage;
    if (bus < kAperBus || bus - kAperBus + n > kAperBytes || !n) return nullptr;
    const uint64_t off = bus - kAperBus, first = off / page, last = (off + n - 1) / page;
    const Entry& e = g_gtt[first];
    if (!e.handle) return nullptr;
    for (uint64_t i = first + 1; i <= last; ++i) // contiguous for the host only within one block of pages
        if (g_gtt[i].handle != e.handle || g_gtt[i].page != e.page + (i - first)) return nullptr;
    auto it = g_host.find(e.handle);
    return it == g_host.end() ? nullptr : it->second.mem.get() + uint64_t{e.page} * page + off % page;
}

} // namespace

namespace fb::i740 {
uint32_t r32(uintptr_t, uintptr_t off) { return g_emu.read32(static_cast<uint32_t>(off)); }
void w32(uintptr_t, uintptr_t off, uint32_t v) { g_emu.write32(static_cast<uint32_t>(off), v); }
uint8_t r8(uintptr_t, uintptr_t off) { return g_emu.read8(static_cast<uint32_t>(off)); }
void w8(uintptr_t, uintptr_t off, uint8_t v) { g_emu.write8(static_cast<uint32_t>(off), v); }
uint8_t* sys_pages(abi::IoRing*, uint32_t pages, uint64_t* bus, uint32_t& handle) {
    if (g_no_pages) return nullptr;
    HostPages& h = g_host[handle = ++g_handles];
    h.mem.reset(new uint8_t[size_t{pages} * kPage]()), h.pages = pages;
    for (uint32_t i = 0; i < pages; ++i) bus[i] = 0x40000000u + uint64_t{handle} * 0x1000000u + uint64_t{pages - 1 - i} * kPage; // not in order
    return h.mem.get();
}
void sys_free(abi::IoRing*, uint32_t handle) {
    for (const Entry& e : g_gtt) check(e.handle != handle, "system pages %u freed while bound in the GART", handle);
    g_host.erase(handle);
}
bool gart_open(abi::IoRing*, uint32_t, agp::AgpBridge& b) {
    if (g_no_gart) return false;
    b = {}, b.present = b.on = true, b.aper_pa = kAperBus, b.aper_size = kAperBytes;
    return true;
}
void gart_close(abi::IoRing*, agp::AgpBridge& b) {
    if (b.on) ++g_closes;
    b.on = false;
}
// As the kernel's op: free pages of the aperture, pages of a block the caller holds
bool gart_bind(abi::IoRing*, const agp::AgpBridge&, uint32_t page, uint32_t shm, uint32_t n) {
    auto it = g_host.find(shm);
    if (!n || page + n > g_gtt.size() || it == g_host.end() || n > it->second.pages) return false;
    for (uint32_t i = 0; i < n; ++i)
        if (g_gtt[page + i].handle) return false;
    for (uint32_t i = 0; i < n; ++i) g_gtt[page + i] = {shm, i};
    ++g_binds;
    return true;
}
void gart_unbind(abi::IoRing*, const agp::AgpBridge&, uint32_t page, uint32_t n) {
    for (uint32_t i = 0; i < n && page + i < g_gtt.size(); ++i) g_gtt[page + i] = {};
    ++g_unbinds;
}
} // namespace fb::i740

namespace {

namespace I = fb::i740;
using I::g_i740;

fb::FbDev* card() { return &g_i740.base; }

// A card as the probe finds it, without the ring
void open_card(uint32_t mb0, uint32_t mb1, bool sgram, bool set_mode = true) {
    g_emu = emu::I740{};
    g_emu.error = [](const std::string& s) { check(false, "card: %s (%s)", s.c_str(), g_where.c_str()); };
    g_emu.agp = agp_host;
    g_host.clear(), g_gtt.assign(g_gtt.size(), Entry{}), g_handles = 0;
    g_emu.configure(mb0, mb1, sgram);
    I::I740Dev& d = g_i740;
    d = I::I740Dev{};
    d.mmio = 0x1000, d.vendor = 0x8086, d.device = 0x7800, d.base.name = "intel-i740";
    d.vga = I::vga_of(&d);
    check(I::size_memory(&d), "memory sizing");
    d.base.pixels = reinterpret_cast<volatile uint32_t*>(g_emu.mem.data());
    I::init_hooks(&d);
    if (set_mode) check(card()->hw_set_mode(card(), 640, 480, 16), "first mode");
}

// --- memory ---

void test_memory() {
    struct C {
        uint32_t mb0, mb1;
        bool sgram;
    };
    // the rows of datasheet Table 4-4
    for (const C c : {C{2, 0, false}, C{0, 2, true}, C{2, 2, false}, C{4, 0, true}, C{0, 4, false}, C{4, 4, true}, C{8, 0, false}, C{0, 8, true}}) {
        g_where = "memory " + std::to_string(c.mb0) + "+" + std::to_string(c.mb1);
        open_card(c.mb0, c.mb1, c.sgram, false);
        const uint32_t mb = c.mb0 + c.mb1;
        const fb::FbDev& b = *card();
        check(g_i740.vram == mb << 20 && g_i740.sgram == c.sgram, "%s: %u KiB", g_where.c_str(), g_i740.vram >> 10);
        const bool big = mb > 4;
        check(g_i740.cursor_off == (big ? 4u << 20 : mb << 20) - 4096 && b.vram_bytes == (big ? mb << 20 : (mb << 20) - 4096) &&
                  b.vram_low_end == (big ? g_i740.cursor_off : 0) && b.vram_heap_start == (big ? 4u << 20 : 0),
              "%s: cursor %x, vram %zx, low end %zx", g_where.c_str(), g_i740.cursor_off, b.vram_bytes, b.vram_low_end);
    }
    g_where = "memory boundary high bits";
    open_card(4, 0, false, false);
    g_emu.xr[0x56] = 0xf4; // bits 7:4 are reserved (3.2.8)
    check(I::size_memory(&g_i740) && g_i740.vram == 4u << 20, "%s", g_where.c_str());
    g_emu.xr[0x56] = 0x0c; // up to 8 MiB (4.8)
    check(I::size_memory(&g_i740) && g_i740.vram == 8u << 20, "memory above 8 MiB: %u KiB", g_i740.vram >> 10);
    g_emu.xr[0x56] = 0;
    check(!I::size_memory(&g_i740), "no memory");
    // a BIOS that runs the memory slower, reserved bits of the DRAM extended control set
    g_where = "2 MiB board";
    open_card(2, 0, false, false);
    check(!card()->hw_set_mode(card(), 1024, 768, 24) && card()->hw_set_mode(card(), 800, 600, 24), "%s: 1024x768x24 does not fit", g_where.c_str());
    g_where = "BIOS memory clock";
    open_card(2, 0, false, false);
    g_emu.xr[0xce] = 0x01, g_emu.xr[0x53] = 0x81;
    check(card()->hw_set_mode(card(), 640, 480, 8) && g_emu.xr[0xce] == 0x01 && g_emu.xr[0x53] == 0x81, "%s: XRCE %x, XR53 %x", g_where.c_str(),
          g_emu.xr[0xce], g_emu.xr[0x53]);
}

// --- clocks ---

// I740CalcVCLK of xf86-video-i740 in floating point, as the reference of the integer synthesizer
double ddx_vclk_err(double mhz) {
    const double ref = 66.66666666667, max_vco = 450.0;
    const int p = static_cast<int>(std::log(max_vco / mhz) / std::log(2.0));
    const double vco = mhz * (1 << p);
    int m = 0, n = 2, m_best = 0, n_best = 0;
    double f_err = 0, err_best = 999999.0;
    do {
        ++n;
        m = static_cast<int>(vco / (ref / n) / 4.0 + 0.5);
        if (m < 3) m = 3;
        const double f = double(m) / (n * (1 << p)) * 4 * ref;
        f_err = 1.0 - mhz / f;
        if (std::fabs(f_err) < 0.005) m_best = m, n_best = n, err_best = f_err;
    } while (std::fabs(f_err) >= 0.001 && (n <= 30 || std::fabs(err_best) > 0.005));
    if (std::fabs(f_err) < 0.001) m_best = m, n_best = n;
    return std::fabs(1.0 - mhz / (double(m_best) / (n_best * (1 << p)) * 4 * ref));
}

void test_vclk() {
    double worst = 0, sum = 0, ddx_sum = 0;
    for (uint32_t khz = 12000; khz <= 203000; khz += 125) {
        uint32_t m, n, p;
        if (!check(I::calc_vclk(khz, m, n, p), "VCLK %u kHz", khz)) return;
        const double f = 4.0 * 200000 / 3 * m / (n * double(1u << p)), err = std::fabs(f - khz) / khz;
        worst = std::max(worst, err);
        sum += err, ddx_sum += ddx_vclk_err(khz / 1000.0);
        if (!check(m >= 3 && m <= 0x401 && n >= 3 && n <= 0x401 && p <= 5 && err < 0.005 && f * (1u << p) <= 450000.5,
                   "VCLK %u kHz: m %u n %u p %u is %g kHz", khz, m, n, p, f))
            return;
    }
    // the best of n up to 30 against the X driver's last one within 0.5 % (or a hit at n 31)
    check(sum <= ddx_sum, "VCLK error sum %g, the X driver's %g", sum, ddx_sum);
    printf("pixel clocks within %.2f per mille, error sum %.3f (X driver %.3f)\n", worst * 1000, sum, ddx_sum);
}

void test_watermark() {
    struct W {
        uint32_t bpp;
        bool sgram;
        uint32_t khz, want;
    };
    for (const W w : {W{8, true, 25175, 0x100d0000}, W{8, false, 200001, 0x18120000}, W{16, false, 65000, 0x16110000}, W{16, false, 140000, 0x2b1a0000},
                      W{16, false, 140001, 0x2a1e0000}, W{16, true, 157500, 0x2c1d0000}, W{24, true, 32000, 0x13100000}, W{24, false, 135000, 0x311f0000},
                      W{24, true, 108000, 0x2c1d0000}})
        check(I::watermark(w.bpp, w.sgram, w.khz) == w.want, "watermark %u bpp %s %u kHz: %x", w.bpp, w.sgram ? "SGRAM" : "SDRAM", w.khz,
              I::watermark(w.bpp, w.sgram, w.khz));
}

// --- display ---

void test_display(bool sgram) {
    open_card(8, 0, sgram);
    struct M {
        uint32_t w, h, depth;
    };
    for (const M m : {M{640, 480, 8}, M{800, 600, 16}, M{1024, 768, 16}, M{1024, 768, 24}, M{1280, 1024, 15}, M{800, 600, 24}, M{1600, 1200, 8}}) {
        g_where = std::string(sgram ? "SGRAM" : "SDRAM") + " mode " + std::to_string(m.w) + "x" + std::to_string(m.h) + "x" + std::to_string(m.depth);
        const uint64_t vclks = g_emu.vclk_writes;
        if (!check(card()->hw_set_mode(card(), m.w, m.h, m.depth), "%s", g_where.c_str())) continue;
        const uint32_t cpp = (m.depth + 7) / 8, pitch = card()->pitch;
        const double hz = g_emu.vclk_khz() * 1000.0 / (g_emu.htotal() * double(g_emu.vtotal()));
        check(g_emu.hdisp() == m.w && g_emu.vdisp() == m.h && pitch == g_emu.pitch_of_crtc() && pitch >= m.w * cpp && pitch % (8 * cpp) == 0 && hz > 55 && hz < 90,
              "%s: CRTC %ux%u pitch %u/%u, %g Hz", g_where.c_str(), g_emu.hdisp(), g_emu.vdisp(), pitch, g_emu.pitch_of_crtc(), hz);
        const double limit = m.depth == 8 ? 203000 : m.depth <= 16 ? 135000 : 94500; // datasheet Table 4-6
        check(g_emu.vclk_khz() <= limit * 1.005 && g_emu.vco_khz() <= 450000.5 && g_emu.vclk_writes > vclks, "%s: VCLK %g kHz, VCO %g", g_where.c_str(),
              g_emu.vclk_khz(), g_emu.vco_khz());
        const uint8_t mode = m.depth == 8 ? 2 : m.depth == 15 ? 4 : m.depth == 16 ? 5 : 6, colexp = m.depth == 8 ? 0 : m.depth <= 16 ? 0x10 : 0x20;
        check((g_emu.xr[0x81] & 15) == mode && (g_emu.misc & 0x0c) == 0x0c && (g_emu.cr[0x40] & 0x80) && (g_emu.xr[0x80] & 0x80) && (g_emu.xr[0x20] & 0x30) == colexp &&
                  (g_emu.xr[0x40] & 3) == 1 && (g_emu.xr[0x0a] & 0x1f) == 3 && (g_emu.xr[0x09] & 3) == 1 && (g_emu.xr[0x53] & 3) == 1 && g_emu.xr[0xce] == 3 &&
                  !(g_emu.mr[0x3c] & 0x20) && !(g_emu.sr[1] & 0x20) && !(g_emu.cr[0x70] & 0x80),
              "%s: pixel pipe %x misc %x XR20 %x", g_where.c_str(), g_emu.xr[0x81], g_emu.misc, g_emu.xr[0x20]);
        const uint32_t bpp = m.depth == 15 ? 16 : m.depth;
        check((g_emu.fwblc & I::kFwLmiMask) == I::watermark(bpp, sgram, g_i740.disp.mode.clock), "%s: watermark %x", g_where.c_str(), g_emu.fwblc);
        uint32_t bad = 0;
        for (uint32_t y = 0; y < m.h; y += 13)
            for (uint32_t x = 0; x < m.w; x += 11) bad += g_emu.shown(x, y, cpp) != 0;
        check(!bad && g_emu.start_of_crtc() == 0, "%s: %u pixels not cleared", g_where.c_str(), bad);
        if (m.depth == 16) check(g_emu.dac[0xff][0] == 0xff && g_emu.dac[0x08][1] == (fb::dac_ramp(16, 8) >> 8 & 255), "%s: gamma ramps", g_where.c_str());
        // a scrolled frame: its start and a misaligned one
        const uint32_t start = 4096 * 3;
        check(card()->hw_set_scanout(card(), start, true) && g_emu.start_of_crtc() == start && !card()->hw_set_scanout(card(), start + 4, false), "%s: start %x",
              g_where.c_str(), g_emu.start_of_crtc());
        check(!card()->hw_set_scanout(card(), static_cast<uint32_t>(card()->vram_low_end), false), "%s: frame over the cursor", g_where.c_str());
        check(card()->hw_set_scanout(card(), 0, false), "%s: back to 0", g_where.c_str());
    }
    g_where = "refused modes";
    check(!card()->hw_set_mode(card(), 1024, 768, 32), "%s: 32 bpp has no blitter", g_where.c_str());
    for (const M m : {M{1600, 1200, 24}, M{1600, 1200, 16}, M{1280, 1024, 24}, M{1152, 864, 24}, M{1600, 1024, 16}})
        check(!card()->hw_set_mode(card(), m.w, m.h, m.depth), "%s: %ux%ux%u is not in the mode table", g_where.c_str(), m.w, m.h, m.depth);
    check(card()->width == 1600 && card()->height == 1200 && card()->bpp == 8, "%s: the old mode stays", g_where.c_str());
}

void test_cursor() {
    open_card(8, 0, true);
    g_where = "cursor";
    std::vector<uint32_t> img(64 * 64, 0);
    for (uint32_t i = 0; i < 64; ++i) img[i * 64 + i] = 0xffffffffu, img[i * 64 + (63 - i)] = 0xff000000u;
    check(card()->hw_cursor_set(card(), img.data(), 3, 5) && card()->hw_cursor_move(card(), 1, 100, true), "%s: set", g_where.c_str());
    const uint8_t* p = &g_emu.mem[g_emu.cursor_base()];
    uint32_t bad = 0;
    for (uint32_t y = 0; y < 64; ++y)
        for (uint32_t x = 0; x < 64; ++x) {
            const bool and_bit = p[y * 16 + x / 8] >> (7 - x % 8) & 1, xor_bit = p[y * 16 + 8 + x / 8] >> (7 - x % 8) & 1;
            const uint32_t v = img[y * 64 + x];
            bad += v == 0xffffffffu ? (and_bit || !xor_bit) : v == 0xff000000u ? (and_bit || xor_bit) : !and_bit;
        }
    check(!bad && g_emu.cursor_base() == g_i740.cursor_off && g_emu.cursor_base() < (4u << 20) && g_emu.cursor_x() == -2 && g_emu.cursor_y() == 95 &&
              (g_emu.xr[0x80] & 0x10) && g_emu.xr[0xa0] == 0x14 && g_emu.cursor_dac[5][0] == 0xff && g_emu.cursor_dac[4][0] == 0 && !(g_emu.xr[0x80] & 1),
          "%s: %u pixels, base %x, at %d,%d", g_where.c_str(), bad, g_emu.cursor_base(), g_emu.cursor_x(), g_emu.cursor_y());
    check(card()->hw_cursor_move(card(), 0, 0, false) && !(g_emu.xr[0x80] & 0x10), "%s: hidden", g_where.c_str());
    check(card()->hw_set_mode(card(), 800, 600, 16) && !(g_emu.xr[0x80] & 0x10) && g_i740.cursor_ready, "%s: hidden after a mode set", g_where.c_str());
}

void test_edid() {
    open_card(4, 0, false, false);
    g_where = "EDID";
    std::vector<uint8_t>& e = g_emu.ddc.edid;
    e.assign(128, 0);
    memset(&e[1], 255, 6);
    e[18] = 1, e[19] = 3, e[20] = 0x80, e[24] = 2, e[35] = 0x21;
    constexpr uint8_t kXga[] = {0x64, 0x19, 0, 0x40, 0x41, 0, 0x26, 0x30, 24, 136, 0x36, 0, 64, 240, 16, 0, 0, 0x18}; // 1024x768 at 60 Hz
    memcpy(&e[54], kXga, sizeof(kXga));
    for (int i = 0; i < 127; ++i) e[127] = static_cast<uint8_t>(e[127] - e[i]);
    const bool read = I::read_edid(&g_i740);
    fb::modes::ModeTiming m;
    const bool pref = g_i740.edid_info.valid && fb::modes::mode_preferred(g_i740.edid_info, I::max_khz(16), m);
    check(read && g_i740.edid.size() == 128 && pref && m.hdisplay == 1024 && m.vdisplay == 768, "EDID over DDC: %zu bytes", g_i740.edid.size());
    check(card()->hw_set_mode(card(), 1024, 768, 16) && std::abs(static_cast<int>(g_emu.vclk_khz()) - 65000) < 330, "%s: the monitor's timing, %g kHz",
          g_where.c_str(), g_emu.vclk_khz());
    g_emu.ddc.edid.clear();
    check(!I::read_edid(&g_i740) && g_i740.edid.empty(), "no monitor");
}

// --- the blitter ---

bool blit_same(const std::vector<uint8_t>& want) { return std::equal(want.begin(), want.begin() + static_cast<ptrdiff_t>(card()->vram_bytes), g_emu.mem.begin()); }

// Fills and copies of 1, 2, 4 byte areas and of the screen's pixels: every byte of memory after each, or refused
void test_blitter(uint32_t rounds) {
    open_card(8, 0, true);
    for (const uint32_t depth : {8u, 15u, 16u, 24u}) {
        check(card()->hw_set_mode(card(), 640, 480, depth), "mode at %u", depth);
        const uint32_t cpp = (depth + 7) / 8;
        g_where = "2D at depth " + std::to_string(depth);
        std::vector<uint8_t> want = g_emu.mem;
        uint32_t done = 0, refused = 0;
        for (uint32_t round = 0; round < rounds; ++round) {
            const uint32_t op = rnd(4), area = op >= 2 ? (rnd(3) == 2 ? 4 : 1 + rnd(2)) : cpp;
            const uint32_t ppx = std::max(area == 1 && cpp == 3 ? 3u : 1u, 8 + rnd(std::min(8191u / area, 1200u) - 8)), pitch = ppx * area;
            const uint32_t at = 8 * rnd(700000), from = rnd(3) ? at : 8 * rnd(700000);
            const uint32_t w = 1 + rnd(std::min(ppx, 900u)), h = 1 + rnd(rnd(8) ? 100 : 9000 / (1 + pitch / 64));
            const uint32_t x = rnd(ppx - w + 1), y = rnd(40);
            uint32_t sx = rnd(ppx - w + 1), sy = rnd(40);
            if (at == from && rnd(2)) // moves by a few pixels and rows
                sx = std::min(ppx - w, static_cast<uint32_t>(std::max(0, static_cast<int>(x) + static_cast<int>(rnd(41)) - 20))),
                sy = static_cast<uint32_t>(std::clamp(static_cast<int>(y + rnd(5)) - 2, 0, 39));
            if (uint64_t{std::max(at, from)} + uint64_t{std::max(y, sy) + h} * pitch > card()->vram_bytes) continue;
            const uint32_t mask = area == 4 ? ~0u : (1u << 8 * area) - 1;
            uint32_t c = (rnd(1u << 16) | rnd(1u << 16) << 16) & mask;
            if (rnd(3) == 0) c = (c & 0xff) * 0x01010101u & mask; // grey: fills at any size
            if (area == 4 && rnd(3) == 0) c = (c & 0xffff) * 0x10001u;
            for (uint32_t i = 0; i < 3000; ++i) want[from + rnd((sy + h) * pitch)] = static_cast<uint8_t>(rnd(256));
            g_emu.mem = want;
            const std::vector<uint8_t> src = want;
            const fb::Area dst{at, pitch, x, y}, sa{from, pitch, sx, sy};
            bool ok = false, can = (w * area) % cpp == 0;
            // the spans of the rectangles in memory: other surfaces that share bytes of them are refused
            const uint64_t d0 = at + uint64_t{y} * pitch + x * area, d1 = at + uint64_t{y + h - 1} * pitch + (x + w) * area;
            const uint64_t s0 = from + uint64_t{sy} * pitch + sx * area, s1 = from + uint64_t{sy + h - 1} * pitch + (sx + w) * area;
            if (op == 0 || op == 2) {
                ok = op == 0 ? card()->hw_fill_rect(card(), at, ppx, x, y, w, h, c) : card()->hw_fill_area(card(), dst, w, h, area, c);
                const uint32_t g = std::__gcd(area, cpp);
                for (uint32_t i = g; i < area; ++i) can &= (c >> 8 * i & 255) == (c >> 8 * (i % g) & 255);
                if (can)
                    for (uint32_t j = 0; j < h; ++j)
                        for (uint32_t i = 0; i < w; ++i) memcpy(&want[at + (y + j) * pitch + (x + i) * area], &c, area);
            } else {
                ok = op == 1 ? card()->hw_blit_2d(card(), at, from, ppx, x, y, sx, sy, w, h) : card()->hw_copy_area(card(), dst, sa, w, h, area);
                can &= at == from || !(d0 < s1 && s0 < d1);
                if (can)
                    for (uint32_t j = 0; j < h; ++j) memcpy(&want[at + (y + j) * pitch + x * area], &src[from + (sy + j) * pitch + sx * area], w * area);
            }
            card()->hw_wait_idle(card());
            if (!can) {
                check(!ok && g_emu.mem == src, "%s: operation %u of %u bytes, %ux%u, pixel %x must be refused", g_where.c_str(), op, area, w, h, c);
                ++refused;
                want = g_emu.mem;
                continue;
            }
            if (!check(ok && blit_same(want), "%s: operation %u of %u bytes, %ux%u at %u,%u of %x from %u,%u of %x, pitch %u", g_where.c_str(), op, area, w,
                       h, x, y, at, sx, sy, from, pitch))
                return;
            ++done;
            want = g_emu.mem;
        }
        printf("%-16s %u operations, %u refused\n", g_where.c_str(), done, refused);
    }
    printf("blitter: %lu fills, %lu copies, %lu packets, %lu FIFO overflows\n", static_cast<unsigned long>(g_emu.fills), static_cast<unsigned long>(g_emu.copies),
           static_cast<unsigned long>(g_emu.packets), static_cast<unsigned long>(g_emu.overflows));
}

// Rows beyond the 13 bit height: the driver splits them
void test_tall() {
    open_card(8, 0, true);
    g_where = "tall fill";
    std::vector<uint8_t> want = g_emu.mem;
    const uint32_t rows = 9000, pitch = 64;
    for (uint32_t j = 0; j < rows; ++j) memset(&want[1024 + j * pitch + 8], 0x5a, 32);
    check(card()->hw_fill_area(card(), fb::Area{1024, pitch, 8, 0}, 32, rows, 1, 0x5a) && (card()->hw_wait_idle(card()), blit_same(want)), "%s", g_where.c_str());
    g_where = "tall copy down";
    for (uint32_t j = 0; j < rows; ++j) memset(&want[1024 + j * pitch + 8], static_cast<int>(j), 32);
    g_emu.mem = want;
    for (uint32_t j = rows; j-- > 0;)
        if (j >= 5) memcpy(&want[1024 + j * pitch + 8], &want[1024 + (j - 5) * pitch + 8], 32);
    check(card()->hw_copy_area(card(), fb::Area{1024, pitch, 8, 5}, fb::Area{1024, pitch, 8, 0}, 32, rows - 5, 1) && (card()->hw_wait_idle(card()), blit_same(want)),
          "%s", g_where.c_str());
}

// --- 3D ---

// The GART as the driver uses it: no GART, no 3D; system pages bound while taken, unbound before they go
void test_gart() {
    g_where = "GART";
    g_no_gart = true;
    open_card(8, 0, true);
    check(!I::init_3d(&g_i740) && !card()->draw_tris && !card()->hw_sys_take, "%s: no 3D without a GART", g_where.c_str());
    g_no_gart = false;
    g_no_pages = true;
    open_card(8, 0, true);
    const uint64_t closes = g_closes;
    check(!I::init_3d(&g_i740) && !card()->draw_tris && !g_i740.agp_on && !g_i740.agp.on && g_closes == closes + 1,
          "%s: no command pages, the GART goes off again", g_where.c_str());
    g_no_pages = false;
    open_card(8, 0, true);
    fb::FbDev& b = *card();
    check(I::init_3d(&g_i740) && b.draw_tris && b.pipe_tex_sys && b.sys_limit == kAperBytes, "%s: 3D hooks", g_where.c_str());
    const uint64_t used = b.sys_used, binds = g_binds;
    uint64_t off[3] = {};
    uint8_t* cpu[3] = {};
    for (uint32_t i = 0; i < 3; ++i) check(b.hw_sys_take(&b, 5000 + i * 70000, off[i], cpu[i]) && off[i] >= I::kSysOff && cpu[i], "%s: take %u", g_where.c_str(), i);
    check(g_binds == binds + 3 && b.sys_used == used + 8192 + 77824 + 147456, "%s: bound, %lu used", g_where.c_str(), static_cast<unsigned long>(b.sys_used - used));
    check(b.hw_sys_cpu(&b, off[1] + 100, 16) == cpu[1] + 100 && !b.hw_sys_cpu(&b, off[1] + 77824 - 8, 16), "%s: CPU views", g_where.c_str());
    check(agp_host(kAperBus + (off[2] - I::kSysOff) + 4096, 8) == cpu[2] + 4096, "%s: the aperture shows the pages", g_where.c_str());
    b.hw_sys_give(&b, off[1]);
    check(!agp_host(kAperBus + (off[1] - I::kSysOff), 4) && b.sys_used == used + 8192 + 147456, "%s: unbound when given back", g_where.c_str());
    uint64_t big = 0;
    uint8_t* p = nullptr;
    check(!b.hw_sys_take(&b, kAperBytes, big, p), "%s: more than the aperture", g_where.c_str());
    b.hw_sys_give(&b, off[0]), b.hw_sys_give(&b, off[2]);
    check(b.sys_used == used, "%s: all given back", g_where.c_str());
}

// What the card has not got becomes what it has, for pictures without notes
void scene(P::State& st, P::Fixed& f) {
    if (f.alpha_func != PipeCompare::kAlways && f.alpha_func != PipeCompare::kNever && (I::fm::iround(f.alpha_ref * 255) & 7)) f.alpha_func = PipeCompare::kAlways;
    P::Sampler& s = st.tex[1][0].samp;
    const bool linear = s.min == abi::PipeFilter::kLinear || s.mag == abi::PipeFilter::kLinear;
    for (abi::PipeWrap& w : s.wrap)
        if ((w == abi::PipeWrap::kClamp && linear) || w == abi::PipeWrap::kClampToBorder || w == abi::PipeWrap::kMirrorClampToEdge) w = abi::PipeWrap::kClampToEdge;
}

void open_3d() {
    g_no_gart = false;
    open_card(8, 0, true);
    I::I740Dev& d = g_i740;
    check(I::init_3d(&d), "3D");
    d.base.mode_missing = on_missing;
    uint64_t tex = 0;
    uint8_t* cpu = nullptr;
    check(d.base.hw_sys_take(&d.base, 8 * kTexRoom, tex, cpu), "pages for the textures");
    g_rig = Rig{};
    g_rig.name = "i740", g_rig.dev = &d.base, g_rig.vram = &g_emu.mem, g_rig.units = 1;
    g_rig.caps = {}, d.base.pipe_caps(&d.base, g_rig.caps);
    g_rig.tex_at = static_cast<uint32_t>(tex), g_rig.second_at = 6u << 20;
    g_rig.bias_below = g_rig.bias_above = 16; // op 13: steps of 1/16
    g_rig.cube_border = false, g_rig.lod_clamps = false, g_rig.mixed_clamps = false, g_rig.in_range = true;
    g_rig.classics = 1u << kModulateEnv | 1u << kReplaceEnv | 1u << kDecal;
    g_rig.color_fmts = {PipeFmt::kB5G6R5Unorm};
    g_rig.depth_for = [](PipeFmt) { return PipeFmt::kZ16Unorm; };
    g_rig.scene = scene;
    g_rig.open = [] { open_3d(); };
    g_rig.finish = [] { card()->hw_wait_idle(card()); };
    g_rig.counts = [] {
        char t[200];
        auto n = [](uint64_t v) { return static_cast<unsigned long>(v); };
        snprintf(t, sizeof(t), "%lu triangles, %lu pixels, %lu batches, %lu stores, %lu flushes, %lu maps, %lu fills, %lu fence writes",
                 n(g_emu.triangles), n(g_emu.pixels), n(g_emu.batches), n(g_emu.stores), n(g_emu.flushes), n(g_emu.map_loads), n(g_emu.fills), n(g_emu.fence_writes));
        return std::string(t);
    };
}

// --- what the hardware has not is named ---

void expect_note(const char* name, const P::Texture* tex, const std::function<void(P::State&, P::Fixed&)>& set) {
    auto f = std::make_unique<P::Fixed>();
    std::unique_ptr<P::State> st(new_state(*f));
    st->ncolor = 1, st->color[0] = window(PipeFmt::kB5G6R5Unorm, kColorAt), st->zs = window(PipeFmt::kZ16Unorm, kDepthAt);
    plain_env(f->unit[0].env), st->blend[0].enable = true;
    if (tex) {
        f->unit[0].flags = abi::kPipeEnvEnable, st->tex[1][0].tex = *tex;
        P::Sampler& m = st->tex[1][0].samp;
        m.mip = abi::PipeMipFilter::kNone, m.min = m.mag;
    }
    set(*st, *f);
    Triangles tri;
    random_triangles(tri, 1, tex ? 2 : 0, *st, false, false, false);
    static constexpr float kXy[3][2] = {{10, 10}, {300, 20}, {150, 190}}; // within the window
    for (uint32_t i = 0; i < 3; ++i) tri.data[size_t{i} * tri.b.stride] = kXy[i][0], tri.data[size_t{i} * tri.b.stride + 1] = kXy[i][1];
    tri.b.fill = true;
    g_notes.clear(), g_where = name;
    const uint64_t before = (g_rig.finish(), g_emu.triangles);
    const bool exact = card()->fixed_exact(card(), *st);
    const bool ok = card()->draw_tris(card(), *st, tri.b);
    g_rig.finish();
    check(ok && !exact && g_notes.size() == 1 && g_notes.count(name) && g_emu.triangles > before, "%s: note \"%s\" (%zu notes: %s, exact %d, drawn %d, %lu triangles)", g_rig.name.c_str(), name, g_notes.size(),
          g_notes.empty() ? "" : g_notes.begin()->c_str(), exact, ok, static_cast<unsigned long>(g_emu.triangles - before));
}

void test_notes() {
    open_3d();
    const P::Texture tex = make_texture(PipeTexTarget::k2D, 32, 32, PipeFmt::kB5G6R5Unorm, 6, g_rig.tex_at);
    auto run = [&](const char* name, bool textured, auto&& set) { expect_note(name, textured ? &tex : nullptr, set); };
    run("blend equation", false, [](P::State& s, P::Fixed&) { s.blend[0].eq_rgb = s.blend[0].eq_a = abi::PipeBlendEq::kMin; });
    run("blend factor", false, [](P::State& s, P::Fixed&) { s.blend[0].src_rgb = abi::PipeBlendFactor::kConstColor; });
    run("logic operation", false, [](P::State& s, P::Fixed&) { s.blend[0].enable = false, s.blend[0].logic = true, s.blend[0].logic_op = abi::PipeLogicOp::kXor; });
    run("colour mask of some channels", false, [](P::State& s, P::Fixed&) { s.blend[0].color_mask = 0xb; });
    run("alpha test reference of 5 bits", false, [](P::State&, P::Fixed& f) { f.alpha_func = PipeCompare::kGreater, f.alpha_ref = 3.0f / 255; });
    run("texture wrap mode without a border", true, [](P::State& s, P::Fixed&) { s.tex[1][0].samp.wrap[0] = abi::PipeWrap::kClampToBorder; });
    run("GL_CLAMP with linear filtering", true, [](P::State& s, P::Fixed&) {
        s.tex[1][0].samp.wrap[1] = abi::PipeWrap::kClamp, s.tex[1][0].samp.mag = s.tex[1][0].samp.min = abi::PipeFilter::kLinear;
    });
    run("texture environment", true, [](P::State&, P::Fixed& f) { f.unit[0].env.op_rgb = static_cast<uint32_t>(PipeEnvOp::kAdd); });
    run("minimum level of detail", true, [](P::State& s, P::Fixed&) { s.tex[1][0].samp.mip = abi::PipeMipFilter::kNearest, s.tex[1][0].samp.min_lod = 1.5f; });
    run("a second texture unit", true, [&](P::State& s, P::Fixed& f) { f.unit[1] = f.unit[0], s.tex[1][1] = s.tex[1][0]; });
    // textures in local memory: the SDM's specification change 2 leaves them to AGP memory; the model refuses them
    P::Texture local = tex;
    local.mem.vram = 4u << 20;
    run("texture in local memory", true, [&](P::State& s, P::Fixed&) { s.tex[1][0].tex = local; });
    g_where = g_rig.name + ", texture formats";
    check(!supported(PipeTexTarget::k2D, 32, 32, PipeFmt::kB8G8R8A8Unorm, 1) && !supported(PipeTexTarget::kCube, 32, 32, PipeFmt::kB5G6R5Unorm, 1) &&
              !supported(PipeTexTarget::k2D, 33, 16, PipeFmt::kB5G6R5Unorm, 1) && !supported(PipeTexTarget::k2D, 2048, 16, PipeFmt::kB5G6R5Unorm, 1) &&
              supported(PipeTexTarget::k2D, 1024, 8, PipeFmt::kB4G4R4A4Unorm, 11) && supported(PipeTexTarget::k2D, 64, 64, PipeFmt::kB5G5R5A1Unorm, 7),
          "%s", g_where.c_str());
}

// The words of the context against those Intel's HAL sent for the same states (docs/I740.md, "Cross-check"): a 640x480
// RGB565 target with Z16 at the HAL's pitch, a 64x64 RGB565 texture, the HAL's states differing from its default context
void test_hal_words() {
    open_3d();
    struct Case {
        const char* name;
        std::function<void(P::State&, P::Fixed&)> set;
        std::vector<std::pair<uint32_t, std::vector<uint32_t>>> want; // op, value or the dwords after the first
    };
    auto map64 = [](uint32_t levels) { return std::vector<uint32_t>{levels, 0x028c0100u, 0x00060006u}; };
    const P::Texture one = make_texture(PipeTexTarget::k2D, 64, 64, PipeFmt::kB5G6R5Unorm, 1, g_rig.tex_at);
    const P::Texture seven = make_texture(PipeTexTarget::k2D, 64, 64, PipeFmt::kB5G6R5Unorm, 7, g_rig.tex_at + kTexRoom);
    const std::vector<Case> cases = {
        {"depth LEQUAL, writes", [](P::State&, P::Fixed&) {}, {{0x03, {1}}, {0x04, {3}}, {0x18, {4}}, {0x81, {0, 0x0540ee9f}}, {0x83, {0, 0xa0}}, {0x80, map64(1)}, {0x10, {1}}, {0x11, {1}}}},
        {"blend SRC_ALPHA, ONE_MINUS_SRC_ALPHA", [](P::State& s, P::Fixed&) {
             s.blend[0].enable = true, s.blend[0].src_rgb = abi::PipeBlendFactor::kSrcAlpha, s.blend[0].dst_rgb = abi::PipeBlendFactor::kOneMinusSrcAlpha;
         }, {{0x06, {1}}, {0x15, {5}}, {0x16, {6}}}},
        {"fog colour 0x123456", [](P::State&, P::Fixed& f) {
             f.fog = abi::PipeFog::kLinear, f.fog_color[0] = 0x12 / 255.0f, f.fog_color[1] = 0x34 / 255.0f, f.fog_color[2] = 0x56 / 255.0f;
         }, {{0x07, {1}}, {0x84, {0x123456}}}},
        {"alpha GREATER 128", [](P::State&, P::Fixed& f) { f.alpha_func = PipeCompare::kGreater, f.alpha_ref = 128 / 255.0f; }, {{0x05, {1}}, {0x19, {0x80}}, {0x1a, {5}}}},
        {"linear filters", [](P::State& s, P::Fixed&) { s.tex[1][0].samp.min = s.tex[1][0].samp.mag = abi::PipeFilter::kLinear; }, {{0x10, {2}}, {0x11, {2}}}},
        {"LINEAR_MIPMAP_LINEAR, 7 levels", [&](P::State& s, P::Fixed&) {
             s.tex[1][0].tex = seven, s.tex[1][0].samp.min = s.tex[1][0].samp.mag = abi::PipeFilter::kLinear, s.tex[1][0].samp.mip = abi::PipeMipFilter::kLinear;
         }, {{0x0a, {0}}, {0x10, {4}}, {0x11, {2}}, {0x80, map64(7)}}},
    };
    for (const Case& k : cases) {
        auto f = std::make_unique<P::Fixed>();
        std::unique_ptr<P::State> st(new_state(*f));
        P::Surface& c = st->color[0];
        st->ncolor = 1, c = window(PipeFmt::kB5G6R5Unorm, kColorAt), st->zs = window(PipeFmt::kZ16Unorm, kDepthAt);
        c.width = c.tex_width = st->zs.width = st->zs.tex_width = 640, c.height = c.tex_height = st->zs.height = st->zs.tex_height = 480;
        c.pitch = 1280, c.mem.size = 1280 * 480, st->zs.mem.size = I::zs_bytes(640, 480);
        st->ds.depth_test = st->ds.depth_write = true, st->ds.depth_func = PipeCompare::kLessEqual;
        plain_env(f->unit[0].env), f->unit[0].flags = abi::kPipeEnvEnable, st->tex[1][0].tex = one;
        P::Sampler& m = st->tex[1][0].samp;
        m.mip = abi::PipeMipFilter::kNone, m.min = m.mag = abi::PipeFilter::kNearest;
        k.set(*st, *f);
        I::Draw w;
        bool failed = false;
        g_notes.clear();
        check(I::prepare(&g_i740, *st, true, w, failed, true) && g_notes.empty(), "HAL words, %s: prepared", k.name);
        std::map<uint32_t, std::vector<uint32_t>> got;
        for (uint32_t i = 0; i < w.ctx.n;) {
            const uint32_t v = w.ctx.w[i], op = v >> 16 & 0xff;
            if (v >> I::kClientShift != I::kCmdState >> I::kClientShift) {
                i += v == I::kOpStippleRow ? 3 : 1;
                continue;
            }
            const uint32_t n = op & 0x80 ? (v & 0xffff) + 1 : 0;
            got[op] = op & 0x80 ? std::vector<uint32_t>(w.ctx.w + i + 1, w.ctx.w + i + 1 + n) : std::vector<uint32_t>{v & 0xffff};
            i += 1 + n;
        }
        for (const auto& [op, v] : k.want) {
            std::vector<uint32_t> g = got.count(op) ? got[op] : std::vector<uint32_t>{};
            if ((op == 0x81 || op == 0x83 || op == 0x80) && !g.empty()) g[op == 0x80 ? 3 : 0] = 0; // addresses of this card
            if (op == 0x80) g.resize(std::min<size_t>(g.size(), 3));
            std::vector<uint32_t> want = v;
            if (op == 0x81 || op == 0x83) want[0] = 0;
            check(g == want, "HAL words, %s: op %x is %x, the HAL's %x", k.name, op, g.empty() ? ~0u : g.size() > 1 ? g[1] : g[0], want.size() > 1 ? want[1] : want[0]);
        }
    }
}

// Depth behind a fence of its pitch from its first use, given back with its memory
void test_fences() {
    open_3d();
    g_where = g_rig.name + ", fences";
    const P::Surface z = window(PipeFmt::kZ16Unorm, kDepthAt);
    const uint32_t want = I::fence_word(kDepthAt, kDepthAt + static_cast<uint32_t>(I::zs_bytes(kW, kH)), I::zs_pitch(kW));
    P::State st{};
    st.zs = z, st.ds.depth_write = true;
    P::Clear c{};
    c.mask = abi::kPipeClearDepth, c.depth = 0.25f;
    check(card()->pipe_clear(card(), st, c) && (g_rig.finish(), g_emu.fence[0] == want), "%s: fence %x for the depth buffer, want %x", g_where.c_str(), g_emu.fence[0], want);
    std::vector<uint16_t> row(kW);
    P::Texture t;
    t.fmt = z.fmt, t.target = PipeTexTarget::k2D, t.width = kW, t.height = kH, t.depth = t.levels = 1, t.mem = z.mem, t.driver_zs = true;
    check(card()->pipe_tex_read(card(), t, 0, 0, 0, kH - 1, kW, 1, row.data()) && row[0] == 16384 && row[kW - 1] == 16384, "%s: depth %u through the fence", g_where.c_str(), row[0]);
    card()->hw_vram_free(card(), z.mem.vram, z.mem.size);
    check(!g_emu.fence[0] && !g_i740.fence[0].pitch, "%s: fence given back, %x", g_where.c_str(), g_emu.fence[0]);
}

} // namespace

int main(int argc, char** argv) {
    const uint32_t rounds = argc > 1 ? static_cast<uint32_t>(atoi(argv[1])) : 2000, pictures = argc > 3 ? static_cast<uint32_t>(atoi(argv[3])) : 300;
    g_seed = argc > 2 ? strtoull(argv[2], nullptr, 0) : 1;
    test_memory(), test_vclk(), test_watermark();
    test_display(true), test_display(false), test_cursor(), test_edid();
    test_blitter(rounds), test_tall();
    g_mem = reinterpret_cast<uint8_t*>(g_vram.data()), g_mem_size = g_vram.size() * sizeof(g_vram[0]);
    test_gart();
    test_notes(), test_fences(), test_hal_words();
    open_3d(), test_pictures(pictures);
    printf("I740 TEST %s (%d checks, %d failed)\n", g_fail ? "FAIL" : "PASS", g_pass + g_fail, g_fail);
    fflush(stdout);
    _Exit(g_fail ? 1 : 0); // the reference's shader cache stays
}
