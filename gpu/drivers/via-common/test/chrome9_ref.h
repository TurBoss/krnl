// IGA1 registers and PLL of via-chrome9 before it moved to via-common (chrome9_display.cc of 52d1ec312), kept as
// the reference that via-common has to match
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/via-chrome9/chrome9_internal.h"

namespace ref {

using fb::chrome9::ModeTiming;

struct PllLimit {
    uint16_t mul_min;
    uint16_t mul_max;
    uint8_t  div;
    uint8_t  rshift;
};

struct Pll {
    uint16_t mul = 86;
    uint8_t  div = 4;
    uint8_t  rshift = 1;
};

constexpr PllLimit kPllLimits[] = {
    { 86,  86, 4, 1},
    {108, 208, 5, 1},
    {110, 208, 5, 2},
    { 83, 112, 3, 3},
    {103, 161, 4, 3},
    {112, 209, 5, 3},
    {142, 161, 4, 4},
    {141, 176, 5, 4},
};

uint32_t pll_rate(const Pll& p) {
    const uint64_t rate = 14318180ULL * p.mul;
    return static_cast<uint32_t>(rate / (static_cast<uint32_t>(p.div) << p.rshift));
}

Pll find_pll(uint32_t clock_hz) {
    Pll best{86, 4, 1};
    uint32_t best_err = 0xFFFFFFFFu;
    for (const auto& lim : kPllLimits) {
        Pll p{0, lim.div, lim.rshift};
        const uint64_t num = (static_cast<uint64_t>(clock_hz) * p.div) << p.rshift;
        uint64_t m = (num + 14318180ULL / 2u) / 14318180ULL;
        if (m < lim.mul_min) m = lim.mul_min;
        if (m > lim.mul_max) m = lim.mul_max;
        p.mul = static_cast<uint16_t>(m);
        const uint32_t rate = pll_rate(p);
        const uint32_t err = (rate > clock_hz) ? (rate - clock_hz) : (clock_hz - rate);
        if (err < best_err) {
            best = p;
            best_err = err;
        }
    }
    return best;
}

struct Iga1ModeState {
    uint8_t cr00, cr01, cr02, cr03, cr04, cr05, cr06, cr07;
    uint8_t cr09, cr10, cr11, cr12, cr13, cr15, cr16;
    uint8_t cr33, cr35_timing, cr35_pitch, cr36, cr45;
    uint8_t sr1c, sr1d, sr16, sr17, sr18, sr22;
    uint8_t sr44, sr45, sr46;
    uint8_t misc;
};

bool build_iga1_mode(const ModeTiming& m, uint32_t pitch, Iga1ModeState& s) {
    if (m.clock_khz < 20000u || m.clock_khz > 230000u) return false;
    if (m.hdisplay < 320u || m.hdisplay > 2048u || m.vdisplay < 200u || m.vdisplay > 2048u) return false;
    if ((m.hdisplay & 7u) != 0u) return false;
    if (m.htotal < m.hsync_end || m.hsync_end <= m.hsync_start || m.hsync_start < m.hdisplay) return false;
    if (m.vtotal < m.vsync_end || m.vsync_end <= m.vsync_start || m.vsync_start < m.vdisplay) return false;
    if (m.hsync_end / 8u - 1u <= m.hsync_start / 8u) return false;
    if (m.htotal - m.hdisplay > 127u * 8u || m.hsync_end - m.hsync_start > 31u * 8u) return false;
    if (m.vtotal - m.vdisplay > 255u || m.vsync_end - m.vsync_start > 15u) return false;
    if ((pitch & 7u) != 0u || pitch < m.hdisplay * 4u || (pitch / 8u) > 0x7FFu) return false;

    const uint32_t htotal       = m.htotal / 8u - 5u;
    const uint32_t hdisplay     = m.hdisplay / 8u - 1u;
    const uint32_t hblank_start = m.hdisplay / 8u;
    const uint32_t hblank_end   = m.htotal / 8u - 1u;
    const uint32_t hsync_start  = m.hsync_start / 8u;
    const uint32_t hsync_end    = m.hsync_end / 8u - 1u;
    const uint32_t vtotal       = m.vtotal - 2u;
    const uint32_t vdisplay     = m.vdisplay - 1u;
    const uint32_t vblank_start = m.vdisplay;
    const uint32_t vblank_end   = m.vtotal - 1u;
    const uint32_t vsync_start  = m.vsync_start;
    const uint32_t vsync_end    = m.vsync_end - 1u;

    if (htotal > 0x1FFu || hdisplay > 0xFFu || hblank_start > 0x1FFu || hsync_start > 0x1FFu ||
        vtotal > 0x7FFu || vdisplay > 0x7FFu || vblank_start > 0x7FFu || vsync_start > 0x7FFu) {
        return false;
    }

    const uint32_t clock_hz = m.clock_khz * 1000u;
    const Pll pll = find_pll(clock_hz);
    const uint32_t rate = pll_rate(pll);
    const uint32_t err = (rate > clock_hz) ? (rate - clock_hz) : (clock_hz - rate);
    const uint32_t tol = (clock_hz / 200u > 100000u) ? (clock_hz / 200u) : 100000u;
    if (err > tol) return false;

    const uint32_t fetch = m.hdisplay / 4u + 4u;
    if (fetch > 0x3FFu) return false;

    s = Iga1ModeState{};
    s.cr00 = static_cast<uint8_t>(htotal);
    s.cr01 = static_cast<uint8_t>(hdisplay);
    s.cr02 = static_cast<uint8_t>(hblank_start);
    s.cr45 = ((hblank_start >> 8) & 1u) ? (1u << 2) : 0u;
    s.cr03 = static_cast<uint8_t>(0x80u | (hblank_end & 0x1Fu));
    s.cr04 = static_cast<uint8_t>(hsync_start);
    s.cr05 = static_cast<uint8_t>((hsync_end & 0x1Fu) | ((hblank_end << 2) & 0x80u));
    s.cr06 = static_cast<uint8_t>(vtotal);
    s.cr07 = static_cast<uint8_t>(
        (1u << 4) |
        (((vtotal >> 8) & 1u) << 0) |
        (((vdisplay >> 8) & 1u) << 1) |
        (((vsync_start >> 8) & 1u) << 2) |
        (((vblank_start >> 8) & 1u) << 3) |
        (((vtotal >> 9) & 1u) << 5) |
        (((vdisplay >> 9) & 1u) << 6) |
        (((vsync_start >> 9) & 1u) << 7));
    s.cr09 = ((vblank_start >> 9) & 1u) ? (1u << 5) : 0u;
    s.cr10 = static_cast<uint8_t>(vsync_start);
    s.cr11 = static_cast<uint8_t>(vsync_end & 0x0Fu);
    s.cr12 = static_cast<uint8_t>(vdisplay);
    s.cr13 = static_cast<uint8_t>(pitch >> 3);
    s.cr15 = static_cast<uint8_t>(vblank_start);
    s.cr16 = static_cast<uint8_t>(vblank_end);
    s.cr33 = static_cast<uint8_t>(((hsync_start >> 4) & (1u << 4)) | ((hblank_end >> 1) & (1u << 5)));
    s.cr35_timing = static_cast<uint8_t>(
        ((vtotal >> 10) & 1u) |
        (((vsync_start >> 10) & 1u) << 1) |
        (((vdisplay >> 10) & 1u) << 2) |
        (((vblank_start >> 10) & 1u) << 3) |
        (1u << 4)); // Line compare bit 10: no split screen past line 1023
    s.cr35_pitch = static_cast<uint8_t>((pitch >> 6) & 0xE0u);
    s.cr36 = ((htotal >> 8) & 1u) ? (1u << 3) : 0u;
    s.sr1c = static_cast<uint8_t>(fetch);
    s.sr1d = static_cast<uint8_t>(fetch >> 8);
    s.sr17 = 0xC7u;
    s.sr16 = 0x90u;
    s.sr18 = 0x90u;
    s.sr22 = 0x08u;
    s.sr44 = static_cast<uint8_t>(pll.mul);
    s.sr45 = static_cast<uint8_t>(pll.rshift << 2);
    s.sr46 = pll.div;
    s.misc = 0x0Cu;
    if (m.nhsync) s.misc |= (1u << 6);
    if (m.nvsync) s.misc |= (1u << 7);
    return true;
}

} // namespace ref
