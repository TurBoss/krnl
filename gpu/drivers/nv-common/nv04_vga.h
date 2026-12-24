// NVIDIA NV04 to NV4x display pieces of nv-riva and nv-curie: the VGA registers in BAR0, the extended CRTC registers of
// a mode, DDC on a pair of CRTC registers, the DAC palette
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/algo_bit.h"
#include "drivers/common/vga_crtc.h"
#include "drivers/common/vga_io.h"
#include "drivers/fb_drv.h"

namespace fb::nv04 {

// VGA windows of BAR0 (offsets 0x3c0 + port): sequencer, graphics and miscellaneous in PRMVIO, CRTC and attributes in
// PRMCIO, the DAC in PRMDIO; head 1 has its CRTC and DAC 0x2000 further (nouveau dispnv04/hw.h NVReadPRMVIO)
constexpr uint32_t kPrmvio = 0x0c0000, kPrmcio = 0x601000, kPrmdio = 0x681000, kHeadStride = 0x2000;

inline uintptr_t vga_window(uintptr_t off, uint32_t head = 0) {
    const uintptr_t port = vga::kLegacyBase + off;
    if (off == vga::kAttr || off == vga::kAttrR || off == vga::kCrIdx || off == vga::kCrIdx + 1 || off == vga::kInStat)
        return kPrmcio + head * kHeadStride + port;
    if (off >= vga::kPelMask && off <= vga::kDacData) return kPrmdio + head * kHeadStride + port;
    return kPrmvio + port;
}

// The extended registers: NV03 locks them with SR06, the others with CR1F
inline void unlock(const vga::Io& io, bool nv03, bool on) {
    if (nv03) io.sr(0x06, on ? 0x57 : 0x99);
    else io.cr(0x1f, on ? 0x57 : 0x99);
    if (on) io.unlock_crtc();
}

// High bits of a mode beyond the VGA registers (nouveau nv_crtc_mode_set_vga): CR25 (screen), CR2D (horizontal), CR41
// (NV10 and later), CR19 (repaint 0: offset bits 10..8)
struct CrtcExt {
    uint8_t screen = 0, horiz = 0, extra = 0, repaint0 = 0;
};
inline CrtcExt crtc_ext(const vga::Crtc& c) {
    auto b = [](uint32_t v, uint32_t bit, uint32_t to) { return static_cast<uint8_t>((v >> bit & 1u) << to); };
    CrtcExt e;
    e.screen = b(c.hblank_end, 6, 4) | b(c.vblank_start, 10, 3) | b(c.vsync_start, 10, 2) | b(c.vdisplay, 10, 1) | b(c.vtotal, 10, 0);
    e.horiz = b(c.htotal, 8, 0) | b(c.hdisplay, 8, 1) | b(c.hblank_start, 8, 2) | b(c.hsync_start, 8, 3);
    e.extra = b(c.vtotal, 11, 0) | b(c.vdisplay, 11, 2) | b(c.vsync_start, 11, 4) | b(c.vblank_start, 11, 6);
    e.repaint0 = static_cast<uint8_t>((c.offset & 0x700u) >> 3);
    return e;
}

// The standard VGA registers of a graphics mode: sequencer, graphics controller, attributes, CRTC 0x00 to 0x18
inline void load_std(const vga::Io& io, const vga::Crtc& c) {
    io.seq_reset(true);
    io.misc(c.misc);
    static constexpr uint8_t kSeq[5] = {0x00, 0x01, 0x0f, 0x00, 0x0e};
    for (uint8_t i = 1; i < 5; ++i) io.sr(i, kSeq[i]);
    io.seq_reset(false);
    static constexpr uint8_t kGr[9] = {0, 0, 0, 0, 0, 0x40, 0x05, 0x0f, 0xff};
    for (uint8_t i = 0; i < 9; ++i) io.gr(i, kGr[i]);
    for (uint8_t i = 0; i < 16; ++i) io.attr(i, i);
    io.attr(0x10, 0x01), io.attr(0x11, 0x00), io.attr(0x12, 0x0f), io.attr(0x13, 0x00), io.attr(0x14, 0x00);
    io.attr_enable();
    io.unlock_crtc();
    for (uint8_t i = 0; i < 25; ++i)
        if (i != 0x11) io.cr(i, c.r[i]);
    io.cr(0x11, c.r[0x11]);
}

// DDC on CRTC registers (nvkm i2c busnv04): drive (write: SCL bit 5, SDA bit 4, bit 0 enables the outputs) and sense
// (read: SCL bit 2, SDA bit 3); the default pairs are 0x3f/0x3e, 0x37/0x36 and on NV4x 0x51/0x50
struct DdcPort {
    vga::Io io;
    uint8_t drive = 0x3f, sense = 0x3e;
};
inline void ddc_set(void* ctx, bool sda, bool scl) {
    const DdcPort& p = *static_cast<const DdcPort*>(ctx);
    p.io.cr(p.drive, static_cast<uint8_t>((p.io.cr(p.drive) & 0xc0u) | (scl ? 0x20u : 0u) | (sda ? 0x10u : 0u) | 1u));
}
inline bool ddc_sda(void* ctx) {
    const DdcPort& p = *static_cast<const DdcPort*>(ctx);
    return p.io.cr(p.sense) & 0x08u;
}
inline bool ddc_scl(void* ctx) {
    const DdcPort& p = *static_cast<const DdcPort*>(ctx);
    return p.io.cr(p.sense) & 0x04u;
}
inline constexpr i2c::BitBangOps kDdcOps = {ddc_set, ddc_sda, ddc_scl};

// The DAC palette at 8 bits per channel: the RGB332 ramps at depth 8, identity else
inline void load_palette(const vga::Io& io, uint32_t depth) {
    io.wr(vga::kPelMask, 0xff);
    io.wr(vga::kDacWIdx, 0);
    for (uint32_t i = 0; i < 256; ++i) {
        const uint32_t c = depth == 8 ? rgb332_palette(i) : i * 0x010101u;
        io.wr(vga::kDacData, static_cast<uint8_t>(c >> 16)), io.wr(vga::kDacData, static_cast<uint8_t>(c >> 8)), io.wr(vga::kDacData, static_cast<uint8_t>(c));
    }
}

} // namespace fb::nv04
