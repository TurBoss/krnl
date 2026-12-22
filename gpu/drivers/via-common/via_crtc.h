// VIA IGA1 display timing (UniChrome, UniChrome Pro, Chrome9): the VGA CRTC with VIA's overflow bits, the
// scanline offset and the fetch count, from openchrome viaIGA1SetDisplayRegister and viafb hw.c
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/common/mode.h"
#include "drivers/common/vga_io.h"
#include <stdint.h>

namespace fb::via {

struct Iga1Timing {
    uint8_t cr[0x19] = {}; // CRTC 0x00 to 0x18; iga1_apply writes the fields only (masks of kCrMask)
    uint8_t cr33 = 0, cr35 = 0, cr36 = 0, cr45 = 0;
    uint16_t fetch = 0;      // SR1C and SR1D[1:0]: 16-byte units of a scanline plus 4
    uint8_t sync_misc = 0;   // miscellaneous output bits 7:6: negative sync polarities
};

// Bits of the registers that belong to the timing
inline constexpr uint8_t kCrMask[0x19] = {0xff, 0xff, 0xff, 0x9f, 0xff, 0x9f, 0xff, 0xff, 0x00, 0x60, 0x00, 0x00, 0x00,
                                          0xff, 0x00, 0x00, 0xff, 0x0f, 0xff, 0xff, 0x00, 0xff, 0xff, 0x00, 0xff};
inline constexpr uint8_t kCr33Mask = 0x30, kCr35Mask = 0xff, kCr36Mask = 0x08;

// wide: 9-bit display end and blank start in CR45 (Chrome9 VX900); bytes_pp of the scanout for the fetch count
inline bool iga1_timing(const modes::ModeTiming& m, uint32_t pitch, uint32_t bytes_pp, bool wide, Iga1Timing& t) {
    if (!m.hdisplay || !m.vdisplay || (m.hdisplay & 7u) || !bytes_pp) return false;
    if (m.htotal < m.hsync_end || m.hsync_end <= m.hsync_start || m.hsync_start < m.hdisplay) return false;
    if (m.vtotal < m.vsync_end || m.vsync_end <= m.vsync_start || m.vsync_start < m.vdisplay) return false;
    // The 5-bit sync end and the 7-bit blank end count from their starts, the 4-bit vertical sync end too
    if (m.hsync_end / 8u - 1u <= m.hsync_start / 8u || uint32_t{m.hsync_end} - m.hsync_start > 31u * 8u) return false;
    if (uint32_t{m.htotal} - m.hdisplay > 127u * 8u || uint32_t{m.vtotal} - m.vdisplay > 255u || uint32_t{m.vsync_end} - m.vsync_start > 15u)
        return false;
    if ((pitch & 7u) || pitch < uint32_t{m.hdisplay} * bytes_pp || pitch / 8u > 0x7ffu) return false;
    const uint32_t htotal = m.htotal / 8u - 5u, hdisplay = m.hdisplay / 8u - 1u, hblank_start = m.hdisplay / 8u;
    const uint32_t hblank_end = m.htotal / 8u - 1u, hsync_start = m.hsync_start / 8u, hsync_end = m.hsync_end / 8u - 1u;
    const uint32_t vtotal = m.vtotal - 2u, vdisplay = m.vdisplay - 1u, vblank_start = m.vdisplay, vblank_end = m.vtotal - 1u;
    const uint32_t vsync_start = m.vsync_start, vsync_end = m.vsync_end - 1u, offset = pitch / 8u;
    const uint32_t hmax = wide ? 0x1ffu : 0xffu;
    if (htotal > 0x1ffu || hdisplay > hmax || hblank_start > hmax || hsync_start > 0x1ffu || vtotal > 0x7ffu || vdisplay > 0x7ffu ||
        vblank_start > 0x7ffu || vsync_start > 0x7ffu)
        return false;
    const uint32_t fetch = m.hdisplay * bytes_pp / 16u + 4u;
    if (fetch > 0x3ffu) return false;
    auto b = [](uint32_t v, uint32_t bit, uint32_t to) { return static_cast<uint8_t>((v >> bit & 1u) << to); };
    t = Iga1Timing{};
    uint8_t* r = t.cr;
    r[0x00] = static_cast<uint8_t>(htotal), r[0x01] = static_cast<uint8_t>(hdisplay), r[0x02] = static_cast<uint8_t>(hblank_start);
    r[0x03] = static_cast<uint8_t>(0x80u | (hblank_end & 0x1fu)), r[0x04] = static_cast<uint8_t>(hsync_start);
    r[0x05] = static_cast<uint8_t>(b(hblank_end, 5, 7) | (hsync_end & 0x1fu));
    r[0x06] = static_cast<uint8_t>(vtotal);
    // line compare 0x7ff: bit 8 in CR07[4], bit 9 in CR09[6], bit 10 in CR35[4]
    r[0x07] = static_cast<uint8_t>(b(vtotal, 8, 0) | b(vdisplay, 8, 1) | b(vsync_start, 8, 2) | b(vblank_start, 8, 3) | 0x10u |
                                   b(vtotal, 9, 5) | b(vdisplay, 9, 6) | b(vsync_start, 9, 7));
    r[0x09] = static_cast<uint8_t>(b(vblank_start, 9, 5) | 0x40u);
    r[0x10] = static_cast<uint8_t>(vsync_start), r[0x11] = static_cast<uint8_t>(vsync_end & 0x0fu);
    r[0x12] = static_cast<uint8_t>(vdisplay), r[0x13] = static_cast<uint8_t>(offset);
    r[0x15] = static_cast<uint8_t>(vblank_start), r[0x16] = static_cast<uint8_t>(vblank_end), r[0x18] = 0xff;
    t.cr33 = static_cast<uint8_t>(b(hsync_start, 8, 4) | b(hblank_end, 6, 5));
    t.cr35 = static_cast<uint8_t>(b(vtotal, 10, 0) | b(vsync_start, 10, 1) | b(vdisplay, 10, 2) | b(vblank_start, 10, 3) | 0x10u |
                                  (offset >> 8 & 7u) << 5);
    t.cr36 = b(htotal, 8, 3);
    t.cr45 = wide ? static_cast<uint8_t>(b(hdisplay, 8, 1) | b(hblank_start, 8, 2)) : 0;
    t.fetch = static_cast<uint16_t>(fetch);
    t.sync_misc = static_cast<uint8_t>((m.flags & modes::kModeNHSync ? 0x40u : 0u) | (m.flags & modes::kModeNVSync ? 0x80u : 0u));
    return true;
}

// Writes the timing with CR00-CR07 unlocked for the time; the caller blanks the screen around it
inline void iga1_apply(const vga::Io& io, const Iga1Timing& t, bool wide) {
    io.unlock_crtc();
    for (uint8_t i = 0; i < 0x19; ++i) {
        const uint8_t m = kCrMask[i];
        if (m == 0xff) io.cr(i, t.cr[i]);
        else if (m) io.cr_rmw(i, static_cast<uint8_t>(~m), static_cast<uint8_t>(t.cr[i] & m));
    }
    io.cr_rmw(0x33, static_cast<uint8_t>(~kCr33Mask), t.cr33);
    io.cr(0x35, t.cr35);
    io.cr_rmw(0x36, static_cast<uint8_t>(~kCr36Mask), t.cr36);
    if (wide) io.cr_rmw(0x45, 0xf9, t.cr45);
    io.sr(0x1c, static_cast<uint8_t>(t.fetch));
    io.sr_rmw(0x1d, 0xfc, static_cast<uint8_t>(t.fetch >> 8 & 3u));
    io.misc(static_cast<uint8_t>((io.misc() & 0x3fu) | t.sync_misc));
    io.lock_crtc();
}

} // namespace fb::via
