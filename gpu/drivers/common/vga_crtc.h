// Standard VGA CRTC register values of a display mode, for chips that time their displays with the VGA CRTC
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// The formulas of xf86 vgaHWInit (hw/xfree86/vgahw/vgaHW.c) without its KGA blanking fix: blanking spans the
// borders, from the display end to the total. No register access; drivers pack the high bits of the wide fields
// into their own overflow registers.

#pragma once

#include "drivers/common/mode.h"
#include <stdint.h>

namespace fb::vga {

struct Crtc {
    uint8_t r[25] = {}; // CRTC 0x00 to 0x18
    uint8_t misc = 0;   // miscellaneous output 0x3c2: sync polarities, colour emulation, RAM enable; clock select 0
    // The fields as programmed, before their low bits go to r: horizontal in character clocks of 8 pixels
    uint32_t htotal = 0, hdisplay = 0, hblank_start = 0, hblank_end = 0, hsync_start = 0, hsync_end = 0;
    uint32_t vtotal = 0, vdisplay = 0, vblank_start = 0, vblank_end = 0, vsync_start = 0, vsync_end = 0;
    uint32_t offset = 0; // CRTC 0x13 with its high bits
};

// False for timings the fields cannot hold at all: below the VGA minimums or beyond 15 bits
inline bool crtc_from_mode(const modes::ModeTiming& m, uint32_t offset, Crtc& c) {
    if (m.htotal < 48 || m.hdisplay < 8 || m.vtotal < 2 || m.vdisplay < 1 || m.htotal > 0x7fff || m.vtotal > 0x7fff) return false;
    c = Crtc{};
    c.htotal = (m.htotal >> 3) - 5u, c.hdisplay = (m.hdisplay >> 3) - 1u;
    c.hblank_start = (m.hdisplay >> 3) - 1u, c.hblank_end = (m.htotal >> 3) - 1u;
    c.hsync_start = m.hsync_start >> 3, c.hsync_end = m.hsync_end >> 3;
    c.vtotal = m.vtotal - 2u, c.vdisplay = m.vdisplay - 1u, c.vblank_start = m.vdisplay - 1u, c.vblank_end = m.vtotal - 1u;
    c.vsync_start = m.vsync_start, c.vsync_end = m.vsync_end, c.offset = offset;
    uint8_t* r = c.r;
    auto b = [](uint32_t v, uint32_t bit, uint32_t to) { return static_cast<uint8_t>((v >> bit & 1u) << to); };
    r[0x00] = static_cast<uint8_t>(c.htotal), r[0x01] = static_cast<uint8_t>(c.hdisplay), r[0x02] = static_cast<uint8_t>(c.hblank_start);
    r[0x03] = static_cast<uint8_t>((c.hblank_end & 0x1fu) | 0x80u), r[0x04] = static_cast<uint8_t>(c.hsync_start);
    r[0x05] = static_cast<uint8_t>(b(c.hblank_end, 5, 7) | (c.hsync_end & 0x1fu));
    r[0x06] = static_cast<uint8_t>(c.vtotal);
    r[0x07] = static_cast<uint8_t>(b(c.vtotal, 8, 0) | b(c.vdisplay, 8, 1) | b(c.vsync_start, 8, 2) | b(c.vblank_start, 8, 3) | 0x10u |
                                   b(c.vtotal, 9, 5) | b(c.vdisplay, 9, 6) | b(c.vsync_start, 9, 7));
    r[0x09] = static_cast<uint8_t>(b(c.vblank_start, 9, 5) | 0x40u);
    r[0x10] = static_cast<uint8_t>(c.vsync_start), r[0x11] = static_cast<uint8_t>((c.vsync_end & 0x0fu) | 0x20u);
    r[0x12] = static_cast<uint8_t>(c.vdisplay), r[0x13] = static_cast<uint8_t>(offset);
    r[0x15] = static_cast<uint8_t>(c.vblank_start), r[0x16] = static_cast<uint8_t>(c.vblank_end);
    r[0x17] = 0xc3u, r[0x18] = 0xffu;
    const uint16_t pol = modes::kModePHSync | modes::kModeNHSync, vpol = modes::kModePVSync | modes::kModeNVSync;
    if ((m.flags & pol) && (m.flags & vpol)) {
        c.misc = static_cast<uint8_t>(0x23u | (m.flags & modes::kModeNHSync ? 0x40u : 0u) | (m.flags & modes::kModeNVSync ? 0x80u : 0u));
    } else { // the polarities of the VGA modes by height
        c.misc = m.vdisplay < 400 ? 0xa3u : m.vdisplay < 480 ? 0x63u : m.vdisplay < 768 ? 0xe3u : 0x23u;
    }
    return true;
}

} // namespace fb::vga
