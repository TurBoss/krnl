// Host test of the Intel i740 driver against a model of the card: memory sizing, VCLK2 against the X driver's
// floating point synthesizer, watermarks, mode setting, scanout, cursor, DDC and the blitter at every depth
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/intel-i740/driver.cc"
#include "drivers/intel-i740/i740_display.cc"
#include "drivers/intel-i740/i740_2d.cc"
#include "drivers/intel-i740/test/emu.h"
#include <algorithm>
#include <cstdarg>
#include <cstdlib>

namespace i2c {
void udelay(uint32_t) {}
} // namespace i2c
namespace usr { // the allocator of the driver's vectors and mode.cc
void* malloc(size_t n) { return ::malloc(n); }
void free(void* p) { ::free(p); }
} // namespace usr

static emu::I740 g_emu;

namespace fb::i740 {
uint32_t r32(uintptr_t, uintptr_t off) { return g_emu.read32(static_cast<uint32_t>(off)); }
void w32(uintptr_t, uintptr_t off, uint32_t v) { g_emu.write32(static_cast<uint32_t>(off), v); }
uint8_t r8(uintptr_t, uintptr_t off) { return g_emu.read8(static_cast<uint32_t>(off)); }
void w8(uintptr_t, uintptr_t off, uint8_t v) { g_emu.write8(static_cast<uint32_t>(off), v); }
} // namespace fb::i740

namespace {

namespace I = fb::i740;
using I::g_i740;

int g_pass = 0, g_fail = 0;
std::string g_where;
uint64_t g_rng = 1;

bool check(bool ok, const char* f, ...) {
    if (ok) return ++g_pass, true;
    ++g_fail;
    if (g_fail <= 40) {
        va_list ap;
        va_start(ap, f);
        printf("FAIL ");
        vprintf(f, ap);
        printf("\n");
        va_end(ap);
    }
    return false;
}
uint32_t rnd(uint32_t n) {
    g_rng ^= g_rng << 13, g_rng ^= g_rng >> 7, g_rng ^= g_rng << 17;
    return n ? static_cast<uint32_t>(g_rng % n) : static_cast<uint32_t>(g_rng);
}

fb::FbDev* dev() { return &g_i740.base; }

// A card as the probe finds it, without the ring
void open_card(uint32_t mb0, uint32_t mb1, bool sgram, bool set_mode = true) {
    g_emu = emu::I740{};
    g_emu.error = [](const std::string& s) { check(false, "card: %s (%s)", s.c_str(), g_where.c_str()); };
    g_emu.configure(mb0, mb1, sgram);
    I::I740Dev& d = g_i740;
    d = I::I740Dev{};
    d.mmio = 0x1000, d.vendor = 0x8086, d.device = 0x7800, d.base.name = "intel-i740";
    d.vga = I::vga_of(&d);
    check(I::size_memory(&d), "memory sizing");
    d.base.pixels = reinterpret_cast<volatile uint32_t*>(g_emu.mem.data());
    I::init_hooks(&d);
    if (set_mode) check(dev()->hw_set_mode(dev(), 640, 480, 16), "first mode");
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
        const fb::FbDev& b = *dev();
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
    check(!dev()->hw_set_mode(dev(), 1024, 768, 24) && dev()->hw_set_mode(dev(), 800, 600, 24), "%s: 1024x768x24 does not fit", g_where.c_str());
    g_where = "BIOS memory clock";
    open_card(2, 0, false, false);
    g_emu.xr[0xce] = 0x01, g_emu.xr[0x53] = 0x81;
    check(dev()->hw_set_mode(dev(), 640, 480, 8) && g_emu.xr[0xce] == 0x01 && g_emu.xr[0x53] == 0x81, "%s: XRCE %x, XR53 %x", g_where.c_str(),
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
        if (!check(dev()->hw_set_mode(dev(), m.w, m.h, m.depth), "%s", g_where.c_str())) continue;
        const uint32_t cpp = (m.depth + 7) / 8, pitch = dev()->pitch;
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
        check(dev()->hw_set_scanout(dev(), start, true) && g_emu.start_of_crtc() == start && !dev()->hw_set_scanout(dev(), start + 4, false), "%s: start %x",
              g_where.c_str(), g_emu.start_of_crtc());
        check(!dev()->hw_set_scanout(dev(), static_cast<uint32_t>(dev()->vram_low_end), false), "%s: frame over the cursor", g_where.c_str());
        check(dev()->hw_set_scanout(dev(), 0, false), "%s: back to 0", g_where.c_str());
    }
    g_where = "refused modes";
    check(!dev()->hw_set_mode(dev(), 1024, 768, 32), "%s: 32 bpp has no blitter", g_where.c_str());
    for (const M m : {M{1600, 1200, 24}, M{1600, 1200, 16}, M{1280, 1024, 24}, M{1152, 864, 24}, M{1600, 1024, 16}})
        check(!dev()->hw_set_mode(dev(), m.w, m.h, m.depth), "%s: %ux%ux%u is not in the mode table", g_where.c_str(), m.w, m.h, m.depth);
    check(dev()->width == 1600 && dev()->height == 1200 && dev()->bpp == 8, "%s: the old mode stays", g_where.c_str());
}

void test_cursor() {
    open_card(8, 0, true);
    g_where = "cursor";
    std::vector<uint32_t> img(64 * 64, 0);
    for (uint32_t i = 0; i < 64; ++i) img[i * 64 + i] = 0xffffffffu, img[i * 64 + (63 - i)] = 0xff000000u;
    check(dev()->hw_cursor_set(dev(), img.data(), 3, 5) && dev()->hw_cursor_move(dev(), 1, 100, true), "%s: set", g_where.c_str());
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
    check(dev()->hw_cursor_move(dev(), 0, 0, false) && !(g_emu.xr[0x80] & 0x10), "%s: hidden", g_where.c_str());
    check(dev()->hw_set_mode(dev(), 800, 600, 16) && !(g_emu.xr[0x80] & 0x10) && g_i740.cursor_ready, "%s: hidden after a mode set", g_where.c_str());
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
    check(dev()->hw_set_mode(dev(), 1024, 768, 16) && std::abs(static_cast<int>(g_emu.vclk_khz()) - 65000) < 330, "%s: the monitor's timing, %g kHz",
          g_where.c_str(), g_emu.vclk_khz());
    g_emu.ddc.edid.clear();
    check(!I::read_edid(&g_i740) && g_i740.edid.empty(), "no monitor");
}

// --- the blitter ---

bool same_memory(const std::vector<uint8_t>& want) { return std::equal(want.begin(), want.begin() + static_cast<ptrdiff_t>(dev()->vram_bytes), g_emu.mem.begin()); }

// Fills and copies of 1, 2, 4 byte areas and of the screen's pixels: every byte of memory after each, or refused
void test_2d(uint32_t rounds) {
    open_card(8, 0, true);
    for (const uint32_t depth : {8u, 15u, 16u, 24u}) {
        check(dev()->hw_set_mode(dev(), 640, 480, depth), "mode at %u", depth);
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
            if (uint64_t{std::max(at, from)} + uint64_t{std::max(y, sy) + h} * pitch > dev()->vram_bytes) continue;
            const uint32_t mask = area == 4 ? ~0u : (1u << 8 * area) - 1;
            uint32_t c = rnd(0) & mask;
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
                ok = op == 0 ? dev()->hw_fill_rect(dev(), at, ppx, x, y, w, h, c) : dev()->hw_fill_area(dev(), dst, w, h, area, c);
                const uint32_t g = std::__gcd(area, cpp);
                for (uint32_t i = g; i < area; ++i) can &= (c >> 8 * i & 255) == (c >> 8 * (i % g) & 255);
                if (can)
                    for (uint32_t j = 0; j < h; ++j)
                        for (uint32_t i = 0; i < w; ++i) memcpy(&want[at + (y + j) * pitch + (x + i) * area], &c, area);
            } else {
                ok = op == 1 ? dev()->hw_blit_2d(dev(), at, from, ppx, x, y, sx, sy, w, h) : dev()->hw_copy_area(dev(), dst, sa, w, h, area);
                can &= at == from || !(d0 < s1 && s0 < d1);
                if (can)
                    for (uint32_t j = 0; j < h; ++j) memcpy(&want[at + (y + j) * pitch + x * area], &src[from + (sy + j) * pitch + sx * area], w * area);
            }
            dev()->hw_wait_idle(dev());
            if (!can) {
                check(!ok && g_emu.mem == src, "%s: operation %u of %u bytes, %ux%u, pixel %x must be refused", g_where.c_str(), op, area, w, h, c);
                ++refused;
                want = g_emu.mem;
                continue;
            }
            if (!check(ok && same_memory(want), "%s: operation %u of %u bytes, %ux%u at %u,%u of %x from %u,%u of %x, pitch %u", g_where.c_str(), op, area, w,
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
    check(dev()->hw_fill_area(dev(), fb::Area{1024, pitch, 8, 0}, 32, rows, 1, 0x5a) && (dev()->hw_wait_idle(dev()), same_memory(want)), "%s", g_where.c_str());
    g_where = "tall copy down";
    for (uint32_t j = 0; j < rows; ++j) memset(&want[1024 + j * pitch + 8], static_cast<int>(j), 32);
    g_emu.mem = want;
    for (uint32_t j = rows; j-- > 0;)
        if (j >= 5) memcpy(&want[1024 + j * pitch + 8], &want[1024 + (j - 5) * pitch + 8], 32);
    check(dev()->hw_copy_area(dev(), fb::Area{1024, pitch, 8, 5}, fb::Area{1024, pitch, 8, 0}, 32, rows - 5, 1) && (dev()->hw_wait_idle(dev()), same_memory(want)),
          "%s", g_where.c_str());
}

} // namespace

int main(int argc, char** argv) {
    const uint32_t rounds = argc > 1 ? static_cast<uint32_t>(atoi(argv[1])) : 2000;
    g_rng = argc > 2 ? strtoull(argv[2], nullptr, 0) : 1;
    test_memory(), test_vclk(), test_watermark();
    test_display(true), test_display(false), test_cursor(), test_edid();
    test_2d(rounds), test_tall();
    printf("I740 TEST %s (%d checks, %d failed)\n", g_fail ? "FAIL" : "PASS", g_pass + g_fail, g_fail);
    return g_fail ? 1 : 0;
}
