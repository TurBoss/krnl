// S3 Savage family: DDC, mode setting and the primary stream (scanout, flips)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "common/ring_client.h"
#include "drivers/s3-savage/savage.h"

namespace fb::savage {

void savage_read_edid(SavageDev* s) {
    // CRAA on the Savage3D, Savage/MX and SuperSavage, CRB1 on the Savage4 and the north bridge chips
    s->ddc_cr = s->family == Family::kSavage3D || s->family == Family::kSavageMX || s->family == Family::kSuperSavage ? 0xaa : 0xb1;
    s3::Ddc ddc;
    ddc.io = &s->io, ddc.cr = s->ddc_cr;
    s->edid = modes::EdidInfo{};
    if (!s3::ddc_read_edid(ddc, s->edid_raw, "savage DDC") || !modes::edid_parse(s->edid_raw.data(), s->edid_raw.size(), s->edid)) return;
    s->base.edid_data = s->edid_raw.data(), s->base.edid_len = s->edid_raw.size();
}

namespace {

// The X driver's RAMDAC limit
uint32_t max_clock(uint32_t bpp) { return bpp >= 24u ? 220000u : 250000u; }

// CR50: engine pixel size and the width of the old 2D engine coordinates
uint8_t cr50(uint32_t cpp, uint32_t pitch_px) {
    uint8_t v = cpp == 1 ? 0x00 : cpp == 2 ? 0x10 : 0x30;
    switch (pitch_px) {
    case 640: return v | 0x40;
    case 800: return v | 0x80;
    case 1024: return v;
    case 1152: return v | 0x01;
    case 1280: return v | 0xc0;
    case 1600: return v | 0x81;
    default: return v | 0xc1; // the global bitmap descriptor
    }
}

void wait_retrace_count(SavageDev* s) {
    const uint32_t c = retrace_count(r32(s->mmio, kStatus2));
    // the counter stops while the display is off: at most 100 ms
    const uint64_t end = s->ring ? usr::clock_us(*s->ring) + 100000u : 0;
    while (retrace_count(r32(s->mmio, kStatus2)) == c && s->ring && usr::clock_us(*s->ring) < end) {}
}

void load_palette(SavageDev* s, uint32_t depth) {
    s->io.wr(vga::kPelMask, 0xff);
    s->io.wr(vga::kDacWIdx, 0);
    for (uint32_t i = 0; i < 256; ++i) {
        const uint32_t c = depth == 8 ? rgb332_palette(i) : i * 0x010101u; // identity ramp of the gamma table
        s->io.wr(vga::kDacData, static_cast<uint8_t>(c >> 16)), s->io.wr(vga::kDacData, static_cast<uint8_t>(c >> 8));
        s->io.wr(vga::kDacData, static_cast<uint8_t>(c));
    }
}

} // namespace

// Primary stream: address and stride from the stream registers (CR69 bit 7) on the desktop chips and the Savage/MX,
// latched at vertical sync with CR66 bit 4 clear
bool savage_scanout(SavageDev* s, uint32_t off, uint32_t pitch, uint32_t cpp, bool tiled, bool vsync) {
    if (off & 7u || off + uint64_t{pitch} * s->base.height > s->base.vram_bytes || pitch > 0x1fffu) return false;
    uint32_t stride;
    if (s->family == Family::kSuperSavage) {
        if (tiled) return false; // its tiled scanout goes through a tiled surface register: not done
        stride = pitch << 4 & 0x7ff0u;
    } else {
        stride = ((pitch * 2u) << 16 & 0x3fffe000u) | (pitch & 0x1fffu);
        if (tiled) stride |= cpp == 4 ? 0xc0000000u : 0x80000000u;
        if (tiled && (pitch % kTilePitch || off % kTileBytes || (cpp != 2 && cpp != 4))) return false;
    }
    if (stride != s->scan_stride) w32(s->mmio, kPstreamStride, stride);
    if (s->family == Family::kSuperSavage) // as the X driver: bit 31 of address 0 and the address in 1, not in the Savage4 manual
        w32(s->mmio, kPstreamFbAddr0, 0x80000000u), w32(s->mmio, kPstreamFbAddr1, off);
    else
        w32(s->mmio, kPstreamFbAddr0, off); // PBS (bit 25) clear: buffer address 0
    if (s->family == Family::kSavageMX) {
        if (stride != s->scan_stride) w32(s->mmio, kPstream2Stride, stride);
        w32(s->mmio, kPstream2FbAddr0, off);
    }
    s->scan_off = off, s->scan_stride = stride, s->scan_tiled = tiled, ++s->flips;
    if (vsync) wait_retrace_count(s);
    return true;
}

bool savage_hw_set_scanout(FbDev* self, uint32_t vram_off, bool vsync) {
    SavageDev* s = dev_of(self);
    return savage_scanout(s, vram_off, self->pitch, self->bpp / 8u, false, vsync);
}

// Register setup of the X driver's SavageModeInit and SavageWriteMode, without the BIOS
bool savage_hw_set_mode(FbDev* self, uint32_t w, uint32_t h, uint32_t depth) {
    SavageDev* s = dev_of(self);
    const vga::Io& io = s->io;
    if (!(self->depths & depth_bit(depth))) return false;
    const uint32_t bpp = depth_bpp(depth), cpp = bpp / 8u;
    modes::ModeTiming m;
    if (!modes::mode_pick(s->edid.valid ? &s->edid : nullptr, w, h, max_clock(bpp), m)) return false;
    // linear rows the 2D engine and a later tiled screen both take
    const uint32_t pitch = fixed::align_to(w * cpp, kTilePitch);
    s3::ExtCrtc c;
    s3::Pll pll;
    if (uint64_t{pitch} * h > self->vram_bytes || !s3::ext_crtc(m, pitch, w * cpp, c) || !s3::pll_calc(m.clock, s3::kPllSavage, pll))
        return false;
    savage_wait_idle(self);

    uint8_t cr67 = 0;
    switch (depth) {
    case 15: cr67 = s->mobile() ? 0x30 : 0x20; break;
    case 16: cr67 = s->mobile() ? 0x50 : 0x40; break;
    case 32: cr67 = 0xd0; break;
    default: break;
    }
    cr67 |= 1u;
    c.vga.r[0x17] = 0xeb;

    s3::unlock_ext(io);
    io.screen_off(true);
    io.cr_rmw(0x67, 0xf1, 0); // no streams processor while the mode changes
    io.cr(0x66, 0x89), io.cr(0x3a, static_cast<uint8_t>(io.cr(0x3a) | 0x95u)), io.cr(0x31, 0x8c);
    io.cr(0x58, static_cast<uint8_t>((io.cr(0x58) & 0x80u) | 0x13u)), io.cr(0x53, 0);
    s3::write_ext_crtc(io, c, true);
    io.cr(0x43, 0), io.cr(0x65, 0), io.cr(0x34, 0x10), io.cr(0x42, 0), io.cr(0x45, 0);
    io.cr(0x50, cr50(cpp, pitch / cpp));
    io.wait_vretrace();
    io.cr(0x69, 0);
    io.cr(0x33, s->mobile() ? 0x00 : 0x08);
    io.cr_rmw(0x86, 0xff, 0x08), io.cr_rmw(0x88, 0xff, 0x10); // block writes off
    if (s->family == Family::kSavage4) io.cr_rmw(0xb0, 0xff, 0x80);
    // DCLK, loaded through SR15 bit 5
    io.sr(0x12, static_cast<uint8_t>(pll.r << 6 | (pll.n & 0x3fu))), io.sr(0x13, static_cast<uint8_t>(pll.m));
    io.sr(0x29, static_cast<uint8_t>((pll.r & 4u) | (pll.m & 0x100u) >> 5 | (pll.n & 0x40u) >> 2));
    io.sr(0x18, 0);
    io.sr(0x1b, depth == 32 ? 0x18 : 0x10); // 8-bit DAC; gamma table for the 24 colour bits
    const uint8_t sr15 = static_cast<uint8_t>(io.sr(0x15) & ~0x21u);
    io.sr(0x15, sr15 | 0x03u), io.sr(0x15, sr15 | 0x23u), io.sr(0x15, sr15 | 0x03u), io.sr(0x15, 0x83);
    if (s->ring) usr::sleep_ms(*s->ring, 1);
    io.wait_vretrace();
    io.cr(0x67, cr67);
    if (!s->mobile()) {
        w32(s->mmio, kFifoControl, 0x010400), w32(s->mmio, kMiuControl, 0);
        w32(s->mmio, kStreamsTimeout, 0x0808), w32(s->mmio, kMiscTimeout, 0x08080810);
    }
    load_palette(s, depth);

    savage_bci_setup(s);
    io.cr(0x40, static_cast<uint8_t>(io.cr(0x40) | 1u));
    if (s->family == Family::kSuperSavage) io.cr_rmw(0x67, 0xff, 0x08);
    else io.cr_rmw(0x69, 0xff, 0x80);
    s->scan_stride = 0;
    self->width = w, self->height = h, self->pitch = pitch, self->set_depth(depth);
    self->fb_bytes = static_cast<size_t>(pitch) * h;
    s->mode = m;
    savage_scanout(s, 0, pitch, cpp, false, false);
    io.screen_off(false);
    usr::KlogLine(*s->ring).s("[savage] ").u(w).s("x").u(h).s(" depth ").u(depth).s(" ").u(m.clock).s(" kHz");
    return true;
}

void savage_hw_get_modes(FbDev* self, gpu::Vec<abi::DrmModeInfo>& out) {
    const SavageDev* s = dev_of(self);
    const uint32_t cpp = self->bpp / 8u;
    if (s->edid.valid)
        for (size_t i = 0; i < s->edid.modes.size(); ++i) {
            const modes::ModeTiming& m = s->edid.modes[i];
            if (m.clock > max_clock(self->bpp) || uint64_t{fixed::align_to(m.hdisplay * cpp, kTilePitch)} * m.vdisplay > self->vram_bytes ||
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

} // namespace fb::savage
