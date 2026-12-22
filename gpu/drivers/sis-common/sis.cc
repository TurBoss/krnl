// SiS 6326, 300 and 315 series shared pieces: unlock, DDC, VCLK, CRT1 overflow and mode set, 2D engine
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/sis-common/sis.h"
#include "drivers/common/vga_crtc.h"

namespace fb::sis {
namespace {

void ddc_set(void* ctx, bool sda, bool scl) {
    static_cast<const vga::Io*>(ctx)->sr_rmw(0x11, 0xfc, static_cast<uint8_t>((sda ? 2u : 0u) | (scl ? 1u : 0u)));
}
bool ddc_sda(void* ctx) { return (static_cast<const vga::Io*>(ctx)->sr(0x11) & 2u) != 0; }
bool ddc_scl(void* ctx) { return (static_cast<const vga::Io*>(ctx)->sr(0x11) & 1u) != 0; }

uint8_t u8(uint32_t v) { return static_cast<uint8_t>(v); }
uint32_t bit(uint32_t v, uint32_t from, uint32_t to) { return ((v >> from) & 1u) << to; }
uint32_t bits2(uint32_t v, uint32_t from, uint32_t to) { return ((v >> from) & 3u) << to; }

// 300 FIFO thresholds (init.c SiS_SetCRT1FIFO_300, SiS_CalcDelay, SiS_DoCalcDelay)
uint32_t fifo_delay_300(const vga::Io& v, uint32_t mclk, uint32_t vclk, uint32_t colorth, bool key_b) {
    static constexpr uint8_t kThTiming[8] = {1, 2, 2, 3, 0, 1, 1, 2};
    static constexpr uint8_t kThLowA[24] = {61, 3, 52, 5, 68, 7, 100, 11, 43, 3, 42, 5, 54, 7, 78, 11, 34, 3, 37, 5, 47, 7, 67, 11};
    static constexpr uint8_t kThLowB[24] = {81, 4, 72, 6, 88, 8, 120, 12, 55, 4, 54, 6, 66, 8, 90, 12, 42, 4, 45, 6, 55, 8, 75, 12};
    const uint32_t t = (v.sr(0x18) & 0x62u) >> 1;
    const uint32_t idx2 = kThTiming[((t >> 3) | t) & 7u];
    const uint32_t idx1 = (((v.sr(0x16) >> 6) & 3u) | ((v.sr(0x14) >> 4) & 0x0cu)) << 1;
    if (idx1 + 1 >= sizeof(kThLowA)) return 0x13; // memory type without a table row
    const uint8_t* th = key_b ? kThLowB : kThLowA;
    const uint32_t num = vclk * colorth * (th[idx1 + 1] * idx2 + th[idx1]), den = mclk * 16u;
    return num / den + (num % den ? 1u : 0u);
}

void fifo_300(const vga::Io& v, uint32_t vclk_mhz, uint32_t depth) {
    static constexpr uint16_t kMclk300[8] = {125, 125, 125, 100, 100, 100, 100, 100}; // SiS300_MCLKData_300 by SR3A
    const uint32_t colorth = depth <= 8 ? 1u : depth <= 16 ? 2u : 4u;
    const uint32_t mclk = kMclk300[v.sr(0x3a) & 7u];
    v.sr_rmw(0x16, 0x3c, u8(v.cr(0x35) & 0xc3u));
    uint32_t b = fifo_delay_300(v, mclk, vclk_mhz, colorth, true);
    b = b < 4 ? 0 : b - 4;
    const uint32_t a = fifo_delay_300(v, mclk, vclk_mhz, colorth, false);
    uint32_t low = (a < b ? b : a) + 1u;
    if (low >= 0x13) {
        v.sr_rmw(0x16, 0xfc, 0);
        low = 0x13;
        if (const uint32_t t = v.sr(0x16) >> 6) v.sr_rmw(0x16, 0x3f, u8((t - 1u) << 6));
    }
    v.sr(0x08, u8((low << 4) | 0x0fu));
    v.sr_rmw(0x0f, 0x9f, u8(((low & 0x10u) << 1) | 0x40u));
    v.sr(0x3b, 0x09);
    v.sr(0x09, u8(low + 3u > 0x0fu ? 0x0fu : low + 3u));
}

// 315: automatic threshold (init.c SiS_SetCRT1FIFO_310)
void fifo_315(const vga::Io& v) {
    v.sr_rmw(0x3d, 0xfe, 0);
    v.sr(0x08, 0xae);
    v.sr_rmw(0x09, 0xf0, 0);
    v.sr(0x08, 0x34);
    v.sr_rmw(0x3d, 0xff, 0x01);
}

// x + w may pass the pitch: callers fold a start below 16 byte alignment into x
bool fits_2d(Gen g, const Surf2d& s, uint32_t x, uint32_t w, uint32_t h) {
    const bool cpp_ok = s.cpp == 1 || s.cpp == 2 || s.cpp == 4;
    return g != Gen::k6326 && cpp_ok && s.pitch && !(s.pitch & 3u) && s.pitch <= k2dMaxPitch && !(s.addr & 15u) &&
           w && h && x + w <= k2dMaxX && h <= k2dMaxRows;
}

// Rows past the coordinate range move into the base at a 16 byte aligned row; the 315 always rebases when
// the pitch keeps the alignment (sis_check_rect, sis315_check_2d)
bool rebase(Gen g, const Surf2d& s, uint32_t& y, uint32_t h, uint32_t& addr) {
    addr = s.addr;
    if (g == Gen::k315 && !(s.pitch & 15u)) {
        addr += y * s.pitch;
        y = 0;
        return true;
    }
    const uint32_t limit = g == Gen::k315 ? k2dMaxRows : k2dMaxX;
    if (y + h <= limit) return true;
    uint32_t rows = 1;
    while ((s.pitch * rows) & 15u) rows <<= 1;
    const uint32_t base_y = y - y % rows;
    if (y - base_y + h > limit) return false;
    addr += base_y * s.pitch;
    y -= base_y;
    return true;
}

uint32_t depth_300(uint32_t cpp) { return cpp == 4 ? 0xc0000000u : cpp == 2 ? 0x80000000u : 0u; }
uint32_t depth_315(uint32_t cpp) { return cpp == 4 ? 0x20000u : cpp == 2 ? 0x10000u : 0u; }

} // namespace

bool unlock(const vga::Io& v) {
    if (!v.ok()) return false;
    v.sr(kSrPassword, kUnlockKey);
    return v.sr(kSrPassword) == kUnlocked;
}

const i2c::BitBangOps kDdcOps = {ddc_set, ddc_sda, ddc_scl};

bool vclk_compute(uint32_t khz, Vclk& out) {
    out = Vclk{};
    if (khz < kVclkMin || khz > kVclkMax) return false;
    // VCO 150..250 MHz with post scaler 1/2/4/8, else 125..150 MHz with 1.5/3/6 (sis_dac.c rules a to c)
    double x = khz / 1000.0, y = 1.0;
    while (x > 31.25) y *= 2.0, x /= 2.0;
    if (x >= 18.25) x *= 8.0, y = 8.0 / y;
    else x *= 12.0, y = 12.0 / y;
    double t = y;
    if (t == 1.5) {
        out.div = 2;
        t *= 2.0;
    }
    if (t > 4.0) {
        out.sbit = true;
        t /= 2.0;
    }
    out.scale = static_cast<uint8_t>(t);
    double best = x;
    for (uint32_t dn = 2; dn <= 32; ++dn) {
        for (uint32_t n = 1; n <= 128; ++n) {
            double e = x - 14.318 * n / dn;
            if (e < 0) e = -e;
            if (e < best) best = e, out.n = u8(n), out.dn = u8(dn);
        }
    }
    if (!out.n) return false;
    out.khz = static_cast<uint32_t>(14318.0 * out.n / out.dn * out.div / (out.scale * (out.sbit ? 2.0 : 1.0)) + 0.5);
    return true;
}

uint8_t sr06_depth(Gen g, uint32_t depth) {
    // 6326: linear and enhanced mode plus 15/16/24 depth (sis_vga.c SISInit); 300/315: ModeType - ModeVGA << 2 | 2
    if (g == Gen::k6326) return depth == 8 ? 0x82 : depth == 15 ? 0x86 : depth == 16 ? 0x8a : depth == 24 ? 0x92 : 0;
    return depth == 8 ? 0x02 : depth == 15 ? 0x06 : depth == 16 ? 0x0a : depth == 32 ? 0x12 : 0;
}

bool crt1_compute(Gen g, const modes::ModeTiming& m, uint32_t depth, uint32_t pitch, Crt1& c) {
    c = Crt1{};
    c.sr06 = sr06_depth(g, depth);
    if (!c.sr06 || (m.flags & modes::kModeInterlace) || (pitch & 7u) || (pitch >> 3) > 0xfffu || m.vsync_start < 1 ||
        m.vsync_end < 1)
        return false;
    c.offset = static_cast<uint16_t>(pitch >> 3);
    // Sync convention: the 6326 programs sync start and end - 1 (SiSVGAInit fixsync), the 300/315 CRT1 a
    // horizontal sync + 3 character clocks and vertical - 1 (SiS_CalcCRRegisters)
    const bool old = g == Gen::k6326;
    const int32_t hshift = old ? -8 : 24;
    modes::ModeTiming t = m;
    t.hsync_start = static_cast<uint16_t>(m.hsync_start + hshift), t.hsync_end = static_cast<uint16_t>(m.hsync_end + hshift);
    t.vsync_start = static_cast<uint16_t>(m.vsync_start - 1), t.vsync_end = static_cast<uint16_t>(m.vsync_end - 1);
    vga::Crtc v;
    if (!vga::crtc_from_mode(t, c.offset, v)) return false;
    for (uint32_t i = 0; i < 25; ++i) c.cr[i] = v.r[i];
    c.misc = u8(v.misc | 0x0c); // internal programmable clock
    if (old) {
        if (v.htotal > 0x1ff || v.vtotal > 0x7ff) return false;
        c.sr12 = u8(bit(v.htotal, 8, 0) | bit(v.hdisplay, 8, 1) | bit(v.hblank_start, 8, 2) | bit(v.hsync_start, 8, 3) |
                    bit(v.hblank_end, 6, 4));
        c.sr0a = u8(((c.offset & 0xf00u) >> 4) | bit(v.vtotal, 10, 0) | bit(v.vdisplay, 10, 1) | bit(v.vblank_start, 10, 2) |
                    bit(v.vsync_start, 10, 3));
        return true;
    }
    if (v.htotal > 0x3ff || v.vtotal > 0x7ff) return false;
    c.cr[0x14] = 0x4f; // SiS_SetCRT1CRTC for modes past ModeVGA
    c.cr[0x17] = 0xa3; // ExtVGATable
    c.sr0a = u8(bit(v.vtotal, 10, 0) | bit(v.vdisplay, 10, 1) | bit(v.vblank_start, 10, 2) | bit(v.vsync_start, 10, 3) |
                bit(v.vblank_end, 8, 4) | bit(m.vsync_end, 4, 5)); // the vendor takes bit 4 of the unadjusted sync end
    c.sr0b = u8(bits2(v.htotal, 8, 0) | bits2(v.hdisplay, 8, 2) | bits2(v.hblank_start, 8, 4) | bits2(v.hsync_start, 8, 6));
    c.sr0c = u8(bits2(v.hblank_end, 6, 0) | bit(v.hsync_end, 5, 2));
    const uint8_t wide = depth == 8 ? 0 : m.hdisplay >= 1600 ? 0x60 : m.hdisplay >= 640 ? 0x40 : 0;
    c.sr0e = u8(wide | ((c.offset >> 8) & 0x0fu));
    const uint32_t unit = static_cast<uint32_t>(c.offset) << 5;
    c.sr10 = u8((unit >> 8) + 1 + ((unit & 0xff) ? 1 : 0));
    return true;
}

bool crt1_set_mode(const vga::Io& v, Gen g, const modes::ModeTiming& m, uint32_t depth, uint32_t pitch) {
    Crt1 c;
    Vclk clk;
    if (g == Gen::k6326 || !crt1_compute(g, m, depth, pitch, c) || !vclk_compute(m.clock, clk)) return false;
    const uint32_t mhz = m.clock / 1000u + 1u; // CSRClock

    // Sequencer, misc, CRTC, attribute and graphics of ExtVGATable (init.h entry 0x0f), display off
    v.sr(0x00, 0x03);
    v.sr(0x01, 0x21);
    v.sr(0x02, 0x0f);
    v.sr(0x03, 0x00);
    v.sr(0x04, 0x0e);
    v.misc(c.misc);
    v.unlock_crtc();
    static constexpr uint8_t kExtCrtc[25] = {0x5f, 0x4f, 0x50, 0x82, 0x54, 0x80, 0x0b, 0x3e, 0x00, 0x40, 0x00, 0x00, 0x00,
                                             0x00, 0x00, 0x00, 0xea, 0x8c, 0xdf, 0x28, 0x40, 0xe7, 0x04, 0xa3, 0xff};
    for (uint8_t i = 0; i < 25; ++i) v.cr(i, kExtCrtc[i]);
    static constexpr uint8_t kExtAttr[21] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 0x01, 0, 0, 0, 0};
    for (uint8_t i = 0; i < 21; ++i) v.attr(i, kExtAttr[i]);
    v.attr_enable();
    static constexpr uint8_t kExtGr[9] = {0, 0, 0, 0, 0, 0x00, 0x05, 0x0f, 0xff}; // GR05 without the 256 colour bit
    for (uint8_t i = 0; i < 9; ++i) v.gr(i, kExtGr[i]);
    for (uint8_t i = 0x0a; i <= 0x0e; ++i) v.sr(i, 0);
    if (g == Gen::k315) v.sr_rmw(0x37, 0xfe, 0);

    // Timings (SiS_SetCRT1CRTC), offset (SiS_SetCRT1Offset), VCLK (SiS_SetCRT1VCLK)
    v.unlock_crtc();
    for (uint8_t i = 0; i <= 7; ++i) v.cr(i, c.cr[i]);
    for (uint8_t i = 0x10; i <= 0x12; ++i) v.cr(i, c.cr[i]);
    v.cr(0x15, c.cr[0x15]);
    v.cr(0x16, c.cr[0x16]);
    v.cr(0x17, c.cr[0x17]);
    v.sr(0x0a, c.sr0a);
    v.sr(0x0b, c.sr0b);
    v.sr(0x0c, c.sr0c);
    v.sr(0x0e, u8(c.sr0e & 0xe0));
    v.cr_rmw(0x09, 0x5f, u8(c.cr[0x09] & 0x20));
    v.cr(0x14, c.cr[0x14]);
    v.sr_rmw(0x0e, 0xf0, u8((c.offset >> 8) & 0x0f));
    v.cr(0x13, c.cr[0x13]);
    v.sr(0x10, c.sr10);
    v.sr_rmw(0x31, 0xcf, 0);
    v.sr(0x2b, vclk_num(clk));
    v.sr(0x2c, vclk_den(clk, true));
    v.sr(0x2d, g == Gen::k315 ? 0x01 : 0x80);

    if (g == Gen::k300) fifo_300(v, mhz, depth);
    else if (g == Gen::k315) fifo_315(v);

    // Mode registers (SiS_SetCRT1ModeRegs)
    v.sr_rmw(0x1f, 0x3f, 0);
    v.sr_rmw(0x06, 0xc0, c.sr06);
    if (g != Gen::k300) {
        v.cr(0x19, 0);
        v.cr_rmw(0x1a, 0xfc, 0);
    }
    const bool line_cmp_off = m.vdisplay >= 1024 || m.vtotal >= 1024 || m.hdisplay >= 1024;
    v.sr_rmw(0x0f, g == Gen::k300 ? 0xf7 : 0xb7, line_cmp_off ? 0x08 : 0);
    if (g == Gen::k315) v.sr_rmw(0x31, 0xfb, 0);
    v.sr_rmw(0x21, 0x1f, 0xa0);
    // VCLK state and DAC speed (SiS_SetVCLKState)
    if (is_300(g)) {
        v.sr_rmw(0x07, 0x7b, mhz > 150 ? 0x80 : 0);
        v.sr_rmw(0x32, 0xf7, mhz >= 150 ? 0x08 : 0);
    } else {
        v.sr_rmw(0x32, 0xf3, mhz >= 166 ? 0x0c : 0);
        if (mhz >= 166) v.sr_rmw(0x1f, 0xe7, 0);
    }
    const uint8_t dac = mhz >= 260 ? 0 : mhz >= 160 ? 1 : mhz >= 135 ? 2 : 3;
    v.sr_rmw(0x07, is_300(g) ? 0xfc : 0xf8, dac);
    if (g == Gen::k315) v.cr(0x52, (v.cr(0x31) & 0x40) ? 0x2c : 0x6c);

    dac_load(v, g, depth);
    v.wait_vretrace();
    v.screen_off(false);
    return true;
}

void crt1_set_start(const vga::Io& v, Gen g, uint32_t offset) {
    const uint32_t base = offset >> 2;
    v.unlock_crtc();
    v.cr(0x0d, u8(base));
    v.cr(0x0c, u8(base >> 8));
    if (g == Gen::k6326) {
        v.sr_rmw(0x27, 0xf0, u8((base >> 16) & 0x0f));
        return;
    }
    v.sr(0x0d, u8(base >> 16));
    if (g == Gen::k315) v.sr_rmw(0x37, 0xfe, u8((base >> 24) & 1));
}

void dac_load(const vga::Io& v, Gen g, uint32_t depth) {
    v.wr(vga::kPelMask, 0xff);
    if (g == Gen::k6326) v.sr_rmw(0x07, 0xfb, depth == 8 ? 0x04 : 0);
    else if (depth != 8) return;
    uint8_t rgb[3 * 64];
    for (uint32_t part = 0; part < 4; ++part) {
        for (uint32_t i = 0; i < 64; ++i) {
            const uint32_t k = part * 64 + i, c = gpu::fmt2d_expand_rgb(abi::Fmt2d::kRgb332, k);
            for (uint32_t n = 0; n < 3; ++n) rgb[i * 3 + n] = depth == 8 ? u8((c >> (16 - 8 * n) & 0xff) >> 2) : u8(k);
        }
        v.dac(u8(part * 64), rgb, 64);
    }
}

bool op2d_fill(Gen g, const Surf2d& d, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t color, Op2d& o, uint8_t rop) {
    o = Op2d{};
    uint32_t addr = 0;
    if (!fits_2d(g, d, x, w, h) || !rebase(g, d, y, h, addr)) return false;
    if (g == Gen::k315) {
        o.put(k2dPatFg, color);
        o.put(k2dDstPitch, 0xfffu << 16 | d.pitch);
        o.put(k2dDstXY, x << 16 | y);
        o.put(k2dRect, h << 16 | w);
        o.put(k2dDstAddr, addr);
        o.put(k2dCommand, depth_315(d.cpp) | uint32_t{rop} << 8);
        return true;
    }
    o.put(k2dSrcPitch, depth_300(d.cpp));
    o.put(k2dDstXY, x << 16 | y);
    o.put(k2dDstAddr, addr);
    o.put(k2dDstPitch, 0xffff0000u | d.pitch);
    o.put(k2dRect, h << 16 | w);
    o.put(k2dPatFg, color);
    o.put(k2dCommand, k2dXInc | k2dYInc | uint32_t{rop} << 8);
    o.put(k2dFire300, 0);
    return true;
}

bool op2d_copy(Gen g, const Surf2d& s, uint32_t sx, uint32_t sy, const Surf2d& d, uint32_t dx, uint32_t dy,
               uint32_t w, uint32_t h, Op2d& o) {
    o = Op2d{};
    if (s.cpp != d.cpp) return false;
    const bool same = s.addr == d.addr && s.pitch == d.pitch;
    uint32_t sa = 0, da = 0;
    if (g == Gen::k315) {
        if (same && !(s.pitch & 15u)) {
            // One base for both, the engine picks the overlap direction (sis315_kpkt_blit)
            const uint32_t top = sy < dy ? sy : dy, x = sx < dx ? sx : dx;
            const uint32_t span = (sx > dx ? sx : dx) + w - x, rows = (sy > dy ? sy : dy) - top + h;
            uint32_t t = top;
            if (!fits_2d(g, s, x, span, rows) || !rebase(g, s, t, rows, sa)) return false;
            sy -= top, dy -= top;
            da = sa;
        } else if (same || !fits_2d(g, s, sx, w, h) || !fits_2d(g, d, dx, w, h) || !rebase(g, s, sy, h, sa) ||
                   !rebase(g, d, dy, h, da)) {
            return false;
        }
        o.put(k2dSrcPitch, s.pitch);
        o.put(k2dDstPitch, 0xfffu << 16 | d.pitch);
        o.put(k2dSrcAddr, sa);
        o.put(k2dDstAddr, da);
        o.put(k2dSrcXY, sx << 16 | sy);
        o.put(k2dDstXY, dx << 16 | dy);
        o.put(k2dRect, h << 16 | w);
        o.put(k2dCommand, depth_315(d.cpp) | k2dRopSrc);
        return true;
    }
    if (!fits_2d(g, s, sx, w, h) || !fits_2d(g, d, dx, w, h) || !rebase(g, s, sy, h, sa) || !rebase(g, d, dy, h, da))
        return false;
    // Overlap inside one surface runs against the move (sis_pkt_blit); rebased overlaps are refused
    uint32_t cmd = k2dRopSrc | k2dXInc | k2dYInc;
    if (same) {
        if (sa != da) return false;
        if (sy < dy) {
            cmd &= ~k2dYInc;
            sy += h - 1, dy += h - 1;
        } else if (sy == dy && sx < dx) {
            cmd &= ~k2dXInc;
            sx += w - 1, dx += w - 1;
        }
    }
    o.put(k2dSrcAddr, sa);
    o.put(k2dSrcPitch, depth_300(s.cpp) | s.pitch);
    o.put(k2dSrcXY, sx << 16 | sy);
    o.put(k2dDstXY, dx << 16 | dy);
    o.put(k2dDstAddr, da);
    o.put(k2dDstPitch, 0xffff0000u | d.pitch);
    o.put(k2dRect, h << 16 | w);
    o.put(k2dCommand, cmd);
    o.put(k2dFire300, 0);
    return true;
}

} // namespace fb::sis
