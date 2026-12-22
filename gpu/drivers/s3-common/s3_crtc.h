// S3 extended CRTC: register unlock, the overflow bits beyond the VGA fields, pitch and FIFO fetch
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Shared by the ViRGE/Trio3D and Savage families: CR3B/CR3C/CR5D/CR5E/CR51/CR90/CR91 as the Savage4 register
// reference (RE046-B) and the ViRGE/VX databooks define them, on top of common/vga_crtc.h.

#pragma once

#include "drivers/common/vga_crtc.h"
#include "drivers/common/vga_io.h"

namespace fb::s3 {

struct ExtLock {
    uint8_t cr38 = 0, cr39 = 0, sr08 = 0;
};

// CR38 = 0x48 opens CR2D-CR3F, CR39 = 0xa5 the system extension registers, SR08 = 0x06 SR09 and up
inline ExtLock unlock_ext(const vga::Io& io) {
    ExtLock l{io.cr(0x38), io.cr(0x39), io.sr(0x08)};
    io.cr(0x38, 0x48), io.cr(0x39, 0xa5), io.sr(0x08, 0x06);
    return l;
}

inline void relock_ext(const vga::Io& io, const ExtLock& l) { io.sr(0x08, l.sr08), io.cr(0x39, l.cr39), io.cr(0x38, l.cr38); }

struct ExtCrtc {
    vga::Crtc vga;
    uint8_t cr3b = 0, cr3c = 0, cr5d = 0, cr5e = 0, cr51 = 0; // cr51: logical screen width bits 9-8 at bits 5-4
    uint8_t cr90 = 0, cr91 = 0;                               // primary stream fetch length L1, enabled
};

inline constexpr uint32_t kMaxPitch = 0x3ffu * 8u; // CR13 with CR51 bits 5-4, in units of 8 bytes

// False for interlaced modes and timings beyond the 9 horizontal and 11 vertical bits CR5D/CR5E carry.
// pitch: bytes per line, a multiple of 8; fetch: bytes of displayed pixels per line.
inline bool ext_crtc(const modes::ModeTiming& m, uint32_t pitch, uint32_t fetch, ExtCrtc& out) {
    if ((m.flags & modes::kModeInterlace) || !pitch || pitch % 8u || pitch > kMaxPitch || !fetch || fetch > 0x800u * 8u) return false;
    out = ExtCrtc{};
    vga::Crtc& c = out.vga;
    if (!vga::crtc_from_mode(m, pitch / 8u, c)) return false;
    if (c.htotal > 0x1ffu || c.hsync_start > 0x1ffu || c.vtotal > 0x7ffu || c.vsync_start > 0x7ffu) return false;
    auto b = [](uint32_t v, uint32_t bit, uint32_t to) { return static_cast<uint8_t>((v >> bit & 1u) << to); };
    // Start of the display FIFO fetch: halfway from sync start to the total, at least 4 characters after the sync
    uint32_t fifo = (c.htotal + c.hsync_start + 1u) / 2u;
    if (fifo - c.hsync_start < 4u) fifo = c.hsync_start + 4u <= c.htotal ? c.hsync_start + 4u : c.htotal + 1u;
    out.cr3b = static_cast<uint8_t>(fifo);
    out.cr3c = static_cast<uint8_t>(c.htotal / 2u);
    out.cr5d = static_cast<uint8_t>(b(c.htotal, 8, 0) | b(c.hdisplay, 8, 1) | b(c.hblank_start, 8, 2) |
                                    (c.hblank_end - c.hblank_start > 64u ? 0x08u : 0u) | b(c.hsync_start, 8, 4) |
                                    (c.hsync_end - c.hsync_start > 32u ? 0x20u : 0u) | b(fifo, 8, 6));
    // Line compare (CR18) stays at its maximum, bit 10 included
    out.cr5e = static_cast<uint8_t>(b(c.vtotal, 10, 0) | b(c.vdisplay, 10, 1) | b(c.vblank_start, 10, 2) | b(c.vsync_start, 10, 4) | 0x40u);
    out.cr51 = static_cast<uint8_t>((pitch / 8u >> 8 & 3u) << 4);
    const uint32_t l1 = (fetch + 7u) / 8u - 1u; // RE046-B CR91: displayed bytes / 8 - 1
    out.cr91 = static_cast<uint8_t>(l1), out.cr90 = static_cast<uint8_t>(0x80u | (l1 >> 8 & 7u));
    out.vga.misc |= 0x0cu; // clock select 3: the programmable DCLK PLL
    return true;
}

// The CRTC with CR00-CR07 unlocked around it; the extended registers must be open (unlock_ext).
// fetch_l1: chips with the primary stream L1 parameter (Savage, ViRGE/DX and later).
inline void write_ext_crtc(const vga::Io& io, const ExtCrtc& c, bool fetch_l1) {
    io.unlock_crtc();
    for (uint8_t i = 0; i < 25; ++i) io.cr(i, i == 0x11 ? static_cast<uint8_t>(c.vga.r[i] & 0x7fu) : c.vga.r[i]);
    io.cr(0x3b, c.cr3b), io.cr(0x3c, c.cr3c), io.cr(0x5d, c.cr5d), io.cr(0x5e, c.cr5e);
    io.cr(0x51, c.cr51); // old start and CPU base bits cleared as the X drivers do
    if (fetch_l1) io.cr(0x91, c.cr91), io.cr(0x90, c.cr90);
    io.cr(0x11, c.vga.r[0x11]);
    io.misc(c.vga.misc);
}

// Display start in 4-byte units through CR0D/CR0C and CR69 (bits 19-16 on the ViRGE, 22-16 on the Savage);
// a non-zero CR69 makes the chips ignore the old start bits in CR31/CR51. CR69 bit 7 (Savage streams) is kept.
inline void set_start(const vga::Io& io, uint32_t byte_off) {
    const uint32_t a = byte_off >> 2;
    io.cr(0x0d, static_cast<uint8_t>(a)), io.cr(0x0c, static_cast<uint8_t>(a >> 8));
    io.cr_rmw(0x69, 0x80, static_cast<uint8_t>(a >> 16 & 0x7fu));
}

} // namespace fb::s3
