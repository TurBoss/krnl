// S3 ViRGE family: DDC, mode setting, the streams processor for 24 bpp, scanout and flips
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "common/ring_client.h"
#include "drivers/s3-virge/virge.h"

namespace fb::virge {

void virge_read_edid(VirgeDev* s) {
    s3::Ddc ddc;
    ddc.mmio = s->mmio;
    s->edid = modes::EdidInfo{};
    if (!s3::ddc_read_edid(ddc, s->edid_raw, "virge DDC") || !modes::edid_parse(s->edid_raw.data(), s->edid_raw.size(), s->edid)) return;
    s->base.edid_data = s->edid_raw.data(), s->base.edid_len = s->edid_raw.size();
}

// Linear window of the largest size and enhanced mode, off after a VGA text mode boot; the window position from BAR 0,
// which some DX boards do not follow (kernel driver s3v_linear_setup). The engine must be idle.
void virge_linear_setup(VirgeDev* s, uint64_t bar0_phys) {
    const vga::Io& io = s->io;
    const uint32_t bar = static_cast<uint32_t>(bar0_phys >> 16);
    if (io.cr(0x59) != (bar >> 8 & 0xffu) || io.cr(0x5a) != (bar & 0xffu))
        io.cr(0x5a, static_cast<uint8_t>(bar)), io.cr(0x59, static_cast<uint8_t>(bar >> 8));
    const uint8_t cr58 = io.cr(0x58), cr31 = io.cr(0x31);
    if ((cr58 & 0x13u) != 0x13u) io.cr(0x58, cr58 | 0x13u);
    if (!(cr31 & 0x08u)) io.cr(0x31, cr31 | 0x08u);
    const uint32_t adv = r32(s->mmio, kAdvFunc);
    if (!(adv & kAdvEnhanced)) w32(s->mmio, kAdvFunc, adv | kAdvEnhanced);
}

namespace {

// RAMDAC limits: the X driver's table, the ViRGE (86C325) and Trio3D from the databook table 8-1
uint32_t max_clock(const VirgeDev* s, uint32_t depth) {
    const bool d24 = depth == 24;
    switch (s->chip) {
    case Chip::kVx: return d24 ? 135000u : 220000u;
    case Chip::kTrio3d2x: return d24 ? 135000u : 230000u;
    case Chip::kDxGx:
    case Chip::kGx2: return d24 ? 135000u : 170000u;
    case Chip::kMx:
    case Chip::kMxMv: return d24 ? 100000u : 135000u;
    default: return d24 ? 56600u : depth == 8 ? 135000u : 94500u;
    }
}

// Above it two pixels per DCLK (pixel multiplexing); 0: none
uint32_t pixmux_clock(const VirgeDev* s, uint32_t depth) {
    if (s->trio3d()) return depth == 24 ? 0u : 115000u;
    if (depth != 8 || s->gx2_series() || s->mx_series()) return 0;
    return s->vx() ? 110000u : 80000u;
}

// The CRTC counts two characters per pixel at 15/16 bpp without the multiplexer (X driver HorizScaleFactor)
bool hscale2(const VirgeDev* s, uint32_t depth, bool mux) {
    return (depth == 15 || depth == 16) && !mux && (s->chip == Chip::kVirge || s->chip == Chip::kDxGx || s->trio3d());
}

void load_palette(VirgeDev* s, uint32_t depth) {
    s->io.wr(vga::kPelMask, 0xff);
    s->io.wr(vga::kDacWIdx, 0);
    for (uint32_t i = 0; i < 256; ++i) {
        const uint32_t c = depth == 8 ? rgb332_palette(i) : i * 0x010101u;
        // 6-bit DAC
        s->io.wr(vga::kDacData, static_cast<uint8_t>(c >> 18 & 0x3fu)), s->io.wr(vga::kDacData, static_cast<uint8_t>(c >> 10 & 0x3fu));
        s->io.wr(vga::kDacData, static_cast<uint8_t>(c >> 2 & 0x3fu));
    }
}

// Primary stream of the full screen from frame buffer address 0 (X driver S3VInitSTREAMS, S3VRestoreSTREAMS)
void streams_on(VirgeDev* s, uint32_t w, uint32_t h, uint32_t pitch, uint32_t depth) {
    const uint32_t fmt = depth == 24 ? 0x06000000u : 0x05000000u;
    const uintptr_t m = s->mmio;
    w32(m, kPstreamCtrl, fmt), w32(m, kColorKeyCtrl, 0), w32(m, kSstreamCtrl, 0x03000000u), w32(m, kChromaKeyUpper, 0);
    w32(m, kSstreamStretch, 0), w32(m, kBlendCtrl, 0x01000000u), w32(m, kPstreamFbAddr0, s->scan_off), w32(m, kPstreamFbAddr1, 0);
    w32(m, kPstreamStride, pitch & 0xfffu), w32(m, kDoubleBuffer, 0), w32(m, kSstreamFbAddr0, 0), w32(m, kSstreamFbAddr1, 0);
    w32(m, kSstreamStride, 1), w32(m, kOpaqueOverlay, 0x40000000u), w32(m, kK1VScale, 0), w32(m, kK2VScale, 0), w32(m, kDdaVert, 0);
    w32(m, kPstreamStart, 0x00010001u), w32(m, kPstreamSize, ((w - 1u) << 16 | h) & 0x07ff07ffu);
    w32(m, kSstreamStart, 0x07ff07ffu), w32(m, kSstreamSize, 0x00010001u);
}

// MCLK with the 14.318 MHz reference from SR10/SR11; the ViRGE/MX boards with less than 60 MHz run a doubled
// reference (the X driver's guess)
bool mx_ref_x2(const VirgeDev* s) {
    const uint32_t n = s->io.sr(0x10), m = s->io.sr(0x11) & 0x7fu;
    const uint64_t khz = s3::kRefHz * (m + 2u) / ((n & 0x1fu) + 2u) / (1u << (n >> 5 & 3u)) / 1000u;
    return khz <= 60000u;
}

} // namespace

bool virge_hw_set_scanout(FbDev* self, uint32_t vram_off, bool vsync) {
    VirgeDev* s = dev_of(self);
    if (vram_off & 7u || vram_off + uint64_t{self->pitch} * self->height > self->vram_bytes) return false;
    if (vsync) s->io.wait_vretrace();
    // the stream address on the chips whose CRTC start the primary stream ignores
    if (s->streams && !s->gx2_series() && !s->mx_series()) w32(s->mmio, kPstreamFbAddr0, vram_off);
    else s3::set_start(s->io, vram_off);
    s->scan_off = vram_off, ++s->flips;
    return true;
}

// Register setup of the X driver's S3VModeInit and S3VWriteMode, without the BIOS
bool virge_hw_set_mode(FbDev* self, uint32_t w, uint32_t h, uint32_t depth) {
    VirgeDev* s = dev_of(self);
    const vga::Io& io = s->io;
    if (!(self->depths & depth_bit(depth))) return false;
    const uint32_t cpp = depth_bpp(depth) / 8u;
    modes::ModeTiming m;
    if (!modes::mode_pick(s->edid.valid ? &s->edid : nullptr, w, h, max_clock(s, depth), m)) return false;
    // rows the engine takes: 8-byte strides below 4 KiB
    const uint32_t pitch = fixed::align_to(w * cpp, 8);
    if (pitch > kMaxStride || w > kMaxCoord || h > kMaxCoord || uint64_t{pitch} * h > self->vram_bytes) return false;
    const uint32_t mux_above = pixmux_clock(s, depth);
    const bool mux = mux_above && m.clock > mux_above;
    modes::ModeTiming crt = m;
    if (hscale2(s, depth, mux))
        crt.hdisplay *= 2, crt.hsync_start *= 2, crt.hsync_end *= 2, crt.htotal *= 2;
    const bool gx2mx = s->gx2_series() || s->mx_series();
    if (s->mx_series()) s->ref_x2 = mx_ref_x2(s);
    const s3::PllLimits& lim = s->vx() ? s3::kPllVirgeVx : gx2mx ? s3::kPllVirgeGx2 : s->trio3d() ? s3::kPllTrio3d : s3::kPllVirge;
    s3::ExtCrtc c;
    s3::Pll pll;
    if (!s3::ext_crtc(crt, pitch, w * cpp, c) || !s3::pll_calc(s->ref_x2 ? m.clock / 2u : m.clock, lim, pll)) return false;

    // colour mode (CR67 bits 7-4) and the streams processor (bits 3-2), which 24 bpp needs and the GX2/MX take for all
    // direct colour depths
    uint8_t cr67 = 0, sr15 = 0x83, sr18 = 0;
    uint32_t fifo = 0x010400;
    bool streams = false;
    switch (depth) {
    case 8: cr67 = mux ? 0x10 : 0x00; break;
    case 15: cr67 = gx2mx ? 0x34 : mux ? 0x20 : 0x30, streams = gx2mx; break;
    case 16: cr67 = gx2mx ? 0x54 : mux ? 0x40 : 0x50, streams = gx2mx; break;
    default: cr67 = gx2mx ? 0x74 : 0xdc, streams = true, fifo = s->vx() ? 0xc098u : 0xc000u; break;
    }
    if (mux && !s->vx()) sr15 |= 0x10, sr18 = 0x80; // DCLK/2 and the pixel multiplexer
    if (s->trio3d()) sr15 = static_cast<uint8_t>((io.sr(0x15) & 0x80u) | 0x03u | (sr15 & 0x10u)); // memory timing of the BIOS

    virge_wait_idle(self);
    s3::unlock_ext(io);
    io.screen_off(true);
    if ((io.cr(0x67) & 0x0cu) == 0x0cu) {
        io.wait_vretrace();
        w32(s->mmio, kFifoControl, 0xc000);
        io.cr_rmw(0x67, static_cast<uint8_t>(~0x0cu), 0);
    }
    s->streams = false;
    if (s->vx()) io.cr(0x63, 0x09), io.cr(0x66, 0x90);
    else io.cr(0x63, gx2mx ? 0x10 : 0x00), io.cr(0x66, 0x89);
    io.cr(0x3a, static_cast<uint8_t>(io.cr(0x3a) | (gx2mx ? 0x90u : 0x95u))); // enhanced 256, no PCI burst
    io.cr(0x31, s->trio3d() ? 0x0c : 0x8c);
    uint8_t cr58 = static_cast<uint8_t>((io.cr(0x58) & 0x80u) | 0x10u);
    const uint64_t inst = s->vram_installed;
    cr58 |= inst <= (1u << 20) ? 0x01u : inst <= (2u << 20) ? 0x02u : s->chip == Chip::kTrio3d2x && inst >= (8u << 20) ? 0x07u : 0x03u;
    if (s->vx()) cr58 |= 0x40u;
    io.cr(0x58, cr58);
    if (!s->trio3d()) io.cr(0x53, 0x08); // new MMIO only
    s3::write_ext_crtc(io, c, s->chip != Chip::kVirge && !s->vx());
    io.cr(0x43, 0), io.cr(0x45, 0), io.cr(0x54, 0), io.cr(0x42, 0);
    // blank delay; CR65 bit 2 must be zero
    const uint8_t blank = s->vx() ? (depth == 24 ? 0x51 : 0x00) : depth == 8 ? 0x00 : depth == 24 ? 0x04 : 0x02;
    if (s->vx()) io.cr(0x65, 0), io.cr(0x6d, blank);
    else io.cr(0x65, static_cast<uint8_t>((blank & 7u) << 3));
    io.cr(0x67, static_cast<uint8_t>((io.cr(0x67) & 0x0fu) | 0x50u));
    if (s->ring) usr::sleep_ms(*s->ring, 10);
    io.cr(0x67, static_cast<uint8_t>(cr67 & ~0x0cu));
    io.cr(0x34, gx2mx ? 0x00 : 0x10);
    if (s->chip != Chip::kMx && !s->trio3d()) io.cr_rmw(0x40, 0xfe, 0); // reserved on the MX
    if (s->mx_series()) io.cr(0x41, depth == 8 ? 0x38 : depth == 15 ? 0x58 : depth == 16 ? 0x48 : 0x77);
    if (gx2mx) {
        io.cr(0x85, 0x12);
        if (s->chip != Chip::kTrio3d2x) io.cr(0x7b, 0x0b), io.cr(0x7d, 0x0b), io.cr(0x87, 0x10), io.cr(0x92, 0), io.cr(0x93, 0);
    }
    if (s->chip == Chip::kDxGx || s->trio3d()) io.cr(0x86, 0x80); // no DAC power saving: bright left edge
    io.cr(0x69, 0), io.cr(0x33, 0x20);

    // DCLK, loaded through SR15 bit 5
    io.sr(0x08, 0x06);
    if (gx2mx) {
        io.sr(0x12, static_cast<uint8_t>((pll.n & 0x1fu) | (pll.r & 3u) << 6)), io.sr(0x13, static_cast<uint8_t>(pll.m));
        io.sr(0x29, static_cast<uint8_t>(pll.r >> 2));
    } else {
        io.sr(0x12, static_cast<uint8_t>(pll.n | pll.r << 5)), io.sr(0x13, static_cast<uint8_t>(pll.m));
    }
    io.sr(0x18, sr18);
    const uint8_t sr15_now = static_cast<uint8_t>(io.sr(0x15) & ~0x21u);
    io.sr(0x15, sr15_now | 0x03u), io.sr(0x15, sr15_now | 0x23u), io.sr(0x15, sr15_now | 0x03u), io.sr(0x15, sr15);
    if (s->trio3d()) io.sr(0x0f, depth != 8 && mux ? 0x10 : 0x00);

    io.wait_vretrace();
    io.cr(0x67, 0x50);
    if (s->ring) usr::sleep_ms(*s->ring, 10);
    io.cr(0x67, cr67);
    s->scan_off = 0;
    if (streams) streams_on(s, w, h, pitch, depth), s->streams = true;
    virge_reset(s, false); // the engine after a mode change, as the X driver resets it
    io.wait_vretrace();
    if (gx2mx) {
        io.cr(0x85, 0x1f); // primary stream threshold
    } else {
        w32(s->mmio, kFifoControl, fifo);
        virge_wait_idle(self), w32(s->mmio, kMiuControl, 0);
        virge_wait_idle(self), w32(s->mmio, kStreamsTimeout, 0x0808);
        virge_wait_idle(self), w32(s->mmio, kMiscTimeout, 0x08080810);
    }
    load_palette(s, depth);
    self->width = w, self->height = h, self->pitch = pitch, self->set_depth(depth);
    self->fb_bytes = static_cast<size_t>(pitch) * h;
    s->mode = m;
    virge_hw_set_scanout(self, 0, false);
    io.screen_off(false);
    if (s->ring) usr::KlogLine(*s->ring).s("[virge] ").u(w).s("x").u(h).s(" depth ").u(depth).s(" ").u(m.clock).s(" kHz");
    return true;
}

void virge_hw_get_modes(FbDev* self, gpu::Vec<abi::DrmModeInfo>& out) {
    const VirgeDev* s = dev_of(self);
    const uint32_t cpp = self->bpp / 8u;
    if (s->edid.valid)
        for (size_t i = 0; i < s->edid.modes.size(); ++i) {
            const modes::ModeTiming& m = s->edid.modes[i];
            const uint32_t pitch = fixed::align_to(m.hdisplay * cpp, 8);
            if (m.clock > max_clock(s, self->depth()) || pitch > kMaxStride || uint64_t{pitch} * m.vdisplay > self->vram_bytes ||
                (m.flags & modes::kModeInterlace))
                continue;
            abi::DrmModeInfo d{};
            d.width = m.hdisplay, d.height = m.vdisplay, d.refresh_hz = modes::mode_refresh(m), d.clock_khz = m.clock;
            d.hsync_start = m.hsync_start, d.hsync_end = m.hsync_end, d.htotal = m.htotal;
            d.vsync_start = m.vsync_start, d.vsync_end = m.vsync_end, d.vtotal = m.vtotal;
            d.flags = (m.preferred ? abi::kDrmModeFlagPreferred : 0u) | (m.hdisplay == self->width && m.vdisplay == self->height ? abi::kDrmModeFlagCurrent : 0u) |
                      (m.flags & modes::kModePHSync ? abi::kDrmModeFlagPHSync : 0u) | (m.flags & modes::kModeNHSync ? abi::kDrmModeFlagNHSync : 0u) |
                      (m.flags & modes::kModePVSync ? abi::kDrmModeFlagPVSync : 0u) | (m.flags & modes::kModeNVSync ? abi::kDrmModeFlagNVSync : 0u);
            out.push(d);
        }
    if (!out.empty()) return;
    abi::DrmModeInfo cur{};
    cur.width = self->width, cur.height = self->height, cur.refresh_hz = s->mode.clock ? modes::mode_refresh(s->mode) : 60u;
    cur.flags = abi::kDrmModeFlagPreferred | abi::kDrmModeFlagCurrent;
    out.push(cur);
}

} // namespace fb::virge
