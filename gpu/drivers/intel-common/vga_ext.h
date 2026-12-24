// Intel i740 and i810/i815 display: extended VGA CRTC, VCLK2 synthesizer and the 64x64 cursor image they share
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// The i810 display core is the i740's (xf86-video-i740 i740_reg.h, i740_driver.c; xf86-video-intel legacy i810, Linux
// i740fb and i810fb): the same CRTC extension registers, the same VCLK2 formula with another reference clock, the same
// cursor planes. The pixel pipe, clock and cursor registers sit in the XR space on the i740, in MMIO on the i810.

#pragma once

#include "abi/cursor.h"
#include "drivers/common/vga_crtc.h"
#include "drivers/common/vga_io.h"

namespace fb::intel::vga_ext {

constexpr uint8_t kCrExtVTotal = 0x30, kCrExtVDisp = 0x31, kCrExtVSync = 0x32, kCrExtVBlank = 0x33, kCrExtHTotal = 0x35;
constexpr uint8_t kCrExtHBlank = 0x39, kCrExtStart = 0x40, kCrExtOffset = 0x41, kCrExtStartHi = 0x42, kCrInterlace = 0x70;
constexpr uint8_t kExtStartEnable = 0x80;
// Pixel pipe configuration 0: 8 bit DAC, hardware cursor, extended palette (the cursor colours at entries 4 and 5)
constexpr uint8_t kDac8Bit = 0x80, kHwCursorEnable = 0x10, kExtPalette = 0x01;
constexpr uint32_t kCursorBytes = 64u * 16u;

// VCLK2: f = m / (n * 2^p) * 4 * ref, ref as ref_num / ref_den kHz; m and n programmed minus 2 in 10 bits, p up to 5
struct Pll {
    uint32_t ref_num = 0, ref_den = 1, max_vco_khz = 0, max_khz = 0;
};
constexpr uint32_t kMaxMn = 0x3ffu + 2u, kMinMn = 3, kMaxP = 5, kTargetMaxN = 30;

inline uint32_t vclk_khz(const Pll& pll, uint32_t m, uint32_t n, uint32_t p) {
    return n ? static_cast<uint32_t>(uint64_t{m} * 4u * pll.ref_num / (uint64_t{pll.ref_den} * (uint64_t{n} << p))) : 0u;
}

// I810CalcVCLK and I740CalcVCLK: the largest post divider under the VCO limit; within 0.5 %, stops below 0.1 % or past n 30
inline bool calc_vclk(const Pll& pll, uint32_t khz, uint32_t& m_out, uint32_t& n_out, uint32_t& p_out) {
    if (!khz || khz > pll.max_khz) return false;
    uint32_t p = 0;
    while (p < kMaxP && uint64_t{khz} << (p + 1u) <= pll.max_vco_khz) ++p;
    const uint64_t vco = uint64_t{khz} << p;
    uint32_t best_m = 0, best_n = 0;
    int64_t best_err = -1, err = 0;
    for (uint32_t n = kMinMn;; ++n) {
        uint64_t m = (vco * n * 2u * pll.ref_den / (uint64_t{pll.ref_num} * 4u) + 1u) / 2u;
        if (m < kMinMn) m = kMinMn;
        if (m > kMaxMn) break;
        const int64_t f = vclk_khz(pll, static_cast<uint32_t>(m), n, p);
        err = f > khz ? f - khz : khz - f;
        if (err * 200 < static_cast<int64_t>(khz) && (best_err < 0 || err < best_err))
            best_m = static_cast<uint32_t>(m), best_n = n, best_err = err;
        if (err * 1000 < static_cast<int64_t>(khz) || n >= kMaxMn || (n >= kTargetMaxN && best_err >= 0)) break;
    }
    if (best_err < 0) return false;
    m_out = best_m, n_out = best_n, p_out = p;
    return true;
}

// Standard CRTC values; the KGA fix of vgaHW blanks the first scanline and character on these chips (both X drivers
// restore CR03, CR05 and CR16 to the computed values)
inline bool crtc_for(const modes::ModeTiming& t, uint32_t pitch, vga::Crtc& c) {
    if (!vga::crtc_from_mode(t, pitch >> 3, c)) return false;
    c.r[0x03] = static_cast<uint8_t>((c.hblank_end & 0x1fu) | 0x80u);
    c.r[0x05] = static_cast<uint8_t>((c.hblank_end & 0x20u) << 2 | (c.hsync_end & 0x1fu));
    c.r[0x16] = static_cast<uint8_t>(c.vblank_end);
    return true;
}

// Miscellaneous output on VCLK2, sequencer, CRTC, graphics controller and attributes for a packed pixel mode, then
// the CRTC extensions with interlace off
inline void write_crtc(const vga::Io& v, const vga::Crtc& c) {
    v.misc(static_cast<uint8_t>(c.misc | 0x0cu));
    v.sr(0x00, 0x01);
    v.sr(0x01, 0x21), v.sr(0x02, 0x0f), v.sr(0x03, 0x00), v.sr(0x04, 0x0e);
    v.sr(0x00, 0x03);
    v.unlock_crtc();
    for (uint8_t i = 0; i < 25u; ++i) v.cr(i, c.r[i]);
    static constexpr uint8_t kGr[9] = {0, 0, 0, 0, 0, 0x40, 0x05, 0x0f, 0xff};
    for (uint8_t i = 0; i < 9u; ++i) v.gr(i, kGr[i]);
    for (uint8_t i = 0; i < 16u; ++i) v.attr(i, i);
    v.attr(0x10, 0x41), v.attr(0x11, 0), v.attr(0x12, 0x0f), v.attr(0x13, 0), v.attr(0x14, 0);
    v.attr_enable();
    v.cr(kCrExtVTotal, static_cast<uint8_t>(c.vtotal >> 8));
    v.cr(kCrExtVDisp, static_cast<uint8_t>(c.vdisplay >> 8));
    v.cr(kCrExtVSync, static_cast<uint8_t>(c.vsync_start >> 8));
    v.cr(kCrExtVBlank, static_cast<uint8_t>(c.vblank_start >> 8));
    v.cr(kCrExtHTotal, static_cast<uint8_t>(c.htotal >> 8));
    v.cr(kCrExtHBlank, static_cast<uint8_t>(c.hblank_end >> 6 & 1u));
    v.cr(kCrExtOffset, static_cast<uint8_t>(c.offset >> 8 & 0x0fu));
    v.cr_rmw(kCrInterlace, 0x7f, 0);
}

// Start address in dwords: CR0D, CR0C, CR42, CR40 with the enable (I740AdjustFrame masks CR40 with 0x00ef0000, i740fb
// with 0x003f0000: bits 16 to 21 go to CR40 bits 0 to 5 here)
inline void write_start(const vga::Io& v, uint32_t off) {
    const uint32_t base = off >> 2;
    v.cr(0x0d, static_cast<uint8_t>(base));
    v.cr(0x0c, static_cast<uint8_t>(base >> 8));
    v.cr(kCrExtStartHi, static_cast<uint8_t>(base >> 22));
    v.cr(kCrExtStart, static_cast<uint8_t>((base >> 16 & 0x3fu) | kExtStartEnable));
}

// 64x64 in two planes per row, MSB first: 8 bytes AND (1 transparent), 8 bytes colour (1 entry 5, 0 entry 4)
inline void cursor_image(const uint32_t* argb, volatile uint8_t* img) {
    for (uint32_t y = 0; y < 64u; ++y) {
        uint8_t mask[8], color[8];
        for (uint32_t b = 0; b < 8u; ++b) mask[b] = 0xff, color[b] = 0;
        for (uint32_t x = 0; x < 64u; ++x) {
            const uint8_t k = argb ? abi::cursor::classify_argb(argb[y * 64u + x]) : 0u;
            const uint8_t bit = static_cast<uint8_t>(0x80u >> (x & 7u));
            if (k) mask[x >> 3] &= static_cast<uint8_t>(~bit);
            if (k == 2u) color[x >> 3] |= bit;
        }
        for (uint32_t b = 0; b < 8u; ++b) {
            img[y * 16u + b] = mask[b];
            img[y * 16u + 8u + b] = color[b];
        }
    }
}

// The cursor colours at DAC entries 4 (black) and 5 (white), written while the extended palette is selected
inline void cursor_colors(const vga::Io& v) {
    static constexpr uint8_t kColors[6] = {0, 0, 0, 0xff, 0xff, 0xff};
    v.wr(vga::kPelMask, 0xff);
    v.dac(4, kColors, 2);
}

} // namespace fb::intel::vga_ext
