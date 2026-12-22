// SGI IMPACT display: VC3, XMAP, DAC, colour map, cursor, buffer select, blanking
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/sgi-impact/impact.h"

namespace fb::impact {

namespace {
constexpr uint32_t kCmapRamp = 0x1d, kCmapCursor = 0x1c; // mgrasBlackCmap's TrueColor ramp, cursor colours 0xfd..0xff
constexpr uint16_t kVc3SramEnd = 0x8000;
constexpr uint32_t kCursor = 32;

void vc3_index(ImpactDev* d, uint8_t reg, uint16_t data) { wr(d, d->chip->vc3 + kVc3IndexData, uint32_t{reg} << 24 | uint32_t{data} << 8); }

// MgrasLoadVC3SRAM: address, then halfwords with a DCB poll every 8; a failed poll ends the load
void vc3_put(ImpactDev* d, uint16_t addr, const uint16_t* w, uint16_t v, uint32_t n, uint16_t term) {
    vc3_write(d, kVc3SramAddr, addr);
    for (uint32_t i = 0; i < n; ++i) {
        if (!(i % 8) && !dcb_wait(d, 8)) return;
        w16(d->mmio, d->chip->vc3 + kVc3Ram, w ? w[i] : i + 1 < n ? v : term);
    }
}

void vc3_fill(ImpactDev* d, uint16_t addr, uint16_t v, uint32_t n, uint16_t term) { vc3_put(d, addr, nullptr, v, n + 1, term); }

// MgrasSetColors: per burst of 32 entries DIBTopScan twice, the ready bit, the byte-swapped address twice
void cmap_write(ImpactDev* d, uint32_t addr, const uint32_t* rgb, uint32_t n) {
    const Chip& c = *d->chip;
    const uint32_t top = d->dib_topscan;
    dcb_wait(d, 1);
    for (uint32_t i = 0; i < n; ++i) {
        if (!(i % 32)) {
            dcb_wait(d, 1);
            xmap_dib(d, 4, top), xmap_dib(d, 4, top);
            dcb_wait(d, 1);
            for (uint32_t k = 0; k < 1000 && !(r8(d->mmio, c.cmap_status) & 8); ++k) {}
            const uint16_t a = abi::bswap16(static_cast<uint16_t>(addr + i));
            w16(d->mmio, c.cmap_addr, a), w16(d->mmio, c.cmap_addr, a);
            xmap_dib(d, 4, top | 0x4000);
            dcb_wait(d, 1);
        } else if (!(i % 32 % 3)) {
            dcb_wait(d, 1);
        }
        wr(d, c.cmap_data, rgb[i] & 0xffffff00u);
    }
    xmap_dib(d, 4, top), xmap_dib(d, 4, top);
}
} // namespace

void vc3_write(ImpactDev* d, uint8_t reg, uint16_t data) {
    if (dcb_wait(d, 8)) vc3_index(d, reg, data);
}

void vc3_load(ImpactDev* d, uint16_t addr, const uint16_t* w, uint32_t n) { vc3_put(d, addr, w, 0, n, 0); }

// MgrasVerifyVC3SRAM: the number of words that differ
uint32_t vc3_verify(ImpactDev* d, uint16_t addr, const uint16_t* w, uint32_t n) {
    vc3_write(d, kVc3SramAddr, addr);
    uint32_t bad = 0;
    for (uint32_t i = 0; i < n; ++i) {
        if (!(i % 8) && !dcb_wait(d, 8)) return bad + n - i;
        bad += r16(d->mmio, d->chip->vc3 + kVc3Ram) != w[i];
    }
    return bad;
}

void xmap_write(ImpactDev* d, uint8_t idx, uint32_t reg, uint32_t v) {
    w8(d->mmio, d->chip->xmap + kXmapIndex, idx);
    wr(d, d->chip->xmap + reg, v);
}

void xmap_dib(ImpactDev* d, uint8_t idx, uint32_t v) { xmap_write(d, idx, kXmapDib, v); }

void dac_write(ImpactDev* d, uint8_t idx, uint8_t v) {
    w8(d->mmio, d->chip->dac_index, idx);
    w8(d->mmio, d->chip->dac_data, v);
}

void vc3_dctl_write(ImpactDev* d) { vc3_write(d, kVc3DisplayCtl, static_cast<uint16_t>(d->vc3_ctl)); }

// The fbdev driver's fixed values: DAC index 4 = 0 / 0xff, display enable 1 / 3; with DPMS also the VC3 timing
void set_blank(ImpactDev* d, bool blank) {
    if (blank == d->blanked) return;
    if (!blank && d->edid_dpms) vc3_dctl_write(d);
    dcb_wait(d, 8);
    dac_write(d, 4, blank ? 0 : 0xff);
    w8(d->mmio, d->chip->dispen, blank ? 1 : 3);
    if (blank && d->edid_dpms) vc3_write(d, kVc3DisplayCtl, 0);
    d->blanked = blank;
}

void cmap_init(ImpactDev* d) {
    gpu::Vec<uint32_t> ramp;
    if (!ramp.resize(256)) return;
    for (uint32_t k = 0; k < 256; ++k) ramp[k] = k << 24 | k << 16 | k << 8;
    cmap_write(d, kCmapRamp << 8, ramp.data(), 256);
}

void cursor_reset(ImpactDev* d) {
    d->cursor_ctl = 1;
    vc3_index(d, kVc3CursorCtl, 1);
}

// The XMAP buffer-select mask of the DIDs: bit 0 shows the second buffer of the screen's DID 0
void show_bank(ImpactDev* d, uint32_t bank) {
    if (d->hung) return;
    const Chip& c = *d->chip;
    if (c.xio)
        for (uint32_t i = 0; i < 10 && rd(d, c.status) & (1u << 19); ++i) {}
    dcb_wait(d, 7);
    w8(d->mmio, c.xmap + kXmapIndex, 0);
    wr(d, c.xmap + kXmapBufSelect, bank & 1);
    w8(d->mmio, c.xmap + kXmapIndex, 4);
    wr(d, c.xmap + kXmapBufSelect, 0);
    w8(d->mmio, c.xmap + kXmapIndex, 0);
    d->shown = bank & 1;
}

// vc3Init's X server layout: frame table 0 at 0x500, table 1 at 0x501 + h, every line on the screen's DID
void did_layout(ImpactDev* d, uint32_t h) {
    static const uint16_t list[2] = {0x0000, 0xffff};
    d->did_frame[0] = 0x500, d->did_frame[1] = 0x501 + h;
    const auto a = static_cast<uint16_t>(d->did_frame[1] + h + 1), m = static_cast<uint16_t>(a + (kVc3SramEnd - a) / 2);
    vc3_load(d, a, list, 2);
    vc3_load(d, m, list, 2);
    vc3_fill(d, static_cast<uint16_t>(d->did_frame[0]), a, h, 0xffff);
    vc3_fill(d, static_cast<uint16_t>(d->did_frame[1]), m, h, 0xffff);
}

// fbdev impact_inithq/initrss/initxmap: the PROM state the 2D paths rely on
void rss_init(ImpactDev* d) {
    const Chip& c = *d->chip;
    for (int i = 0; i < 6 && !d->flow_active; ++i) wr(d, c.fifo_reg[i], i ? c.fifo_val[i] : d->cfifo_hw);
    Cmds k(d);
    k.rss(kRssColorMaskLsbsA, 0xffffff).rss(kRssColorMaskLsbsB, 0xffffff).rss(kRssColorMaskMsbs, 0);
    k.rss(kRssXfrMaskLo, 0xffffff).rss(kRssXfrMaskHi, 0xffffff).rss(kRssDrbPointers, d->drb_draw);
    k.rss(kRssConfig, 0xcac).rss(kRssXyWin, (d->height - 1) << 16);
    k.flush();
    w8(d->mmio, c.xmap + kXmapPp1Select, 0x01);
    if (d->did0_mode) xmap_write(d, 0x00, kXmapMainMode, d->did0_mode);
}

// mgrasDisplayCursor: plane 0 = source, plane 1 = the second colour, 2 halfwords per row, leftmost pixel in bit 15;
// then CMAP entries 0x1cfd..0x1cff. The 32x32 window of the 64x64 image holds the hot spot; alpha >= 0x80 shows,
// bright pixels take the first colour.
bool hw_cursor_set_hook(FbDev* self, const uint32_t* argb, uint32_t hot_x, uint32_t hot_y) {
    ImpactDev* d = dev_of(self);
    if (d->hung || !argb) return false;
    const uint32_t ox = hot_x >= kCursor ? hot_x - kCursor + 1 : 0, oy = hot_y >= kCursor ? hot_y - kCursor + 1 : 0;
    uint16_t img[128] = {};
    uint32_t rgb[3] = {0, 0xffffff00u, 0};
    for (uint32_t r = 0; r < kCursor; ++r)
        for (uint32_t x = 0; x < kCursor; ++x) {
            const uint32_t v = argb[(oy + r) * 64 + ox + x];
            if (v >> 24 < 0x80) continue;
            const uint32_t lum = (v >> 16 & 0xff) * 3 + (v >> 8 & 0xff) * 6 + (v & 0xff);
            const auto bit = static_cast<uint16_t>(0x8000u >> (x & 15));
            if (lum >= 1280) img[r * 2 + x / 16] |= bit, rgb[0] = v << 8;
            else img[64 + r * 2 + x / 16] |= bit, rgb[1] = v << 8;
        }
    d->cur_hot_x = static_cast<int32_t>(hot_x - ox), d->cur_hot_y = static_cast<int32_t>(hot_y - oy);
    d->cursor_ctl = 0;
    if (dcb_wait(d, 1)) vc3_index(d, kVc3CursorCtl, 0);
    if (dcb_wait(d, 1)) vc3_index(d, kVc3SramAddr, kVc3CursorSram);
    for (uint32_t i = 0; i < 128; ++i) {
        if (!(i % 8) && !dcb_wait(d, 1)) return false;
        w16(d->mmio, d->chip->vc3 + kVc3Ram, img[i]);
    }
    if (dcb_wait(d, 1)) vc3_index(d, 0x01, kVc3CursorSram);
    d->cursor_ctl = d->cur_on ? 3 : 0;
    vc3_index(d, kVc3CursorCtl, static_cast<uint16_t>(d->cursor_ctl));
    cmap_write(d, kCmapCursor << 8 | 0xfd, rgb, 3);
    return !d->hung;
}

// MgrasPositionCursor: VC3 registers 2/3 = position - hot spot + 31, the image's last pixel
bool hw_cursor_move_hook(FbDev* self, int32_t x, int32_t y, bool visible) {
    ImpactDev* d = dev_of(self);
    if (d->hung) return false;
    if (visible && dcb_wait(d, 7)) {
        vc3_index(d, kVc3CursorX, static_cast<uint16_t>(x - d->cur_hot_x + 31));
        vc3_index(d, kVc3CursorY, static_cast<uint16_t>(y - d->cur_hot_y + 31));
    }
    if (visible != d->cur_on) {
        d->cur_on = visible, d->cursor_ctl = visible ? 3 : 0;
        if (dcb_wait(d, 1)) vc3_index(d, kVc3CursorCtl, static_cast<uint16_t>(d->cursor_ctl));
    }
    return !d->hung;
}

// The PROM-booted state: cursor off, RSS defaults, display on, the TrueColor ramp; then the monitor's modes
bool display_init(ImpactDev* d) {
    cursor_reset(d);
    rss_init(d);
    d->blanked = true;
    set_blank(d, false);
    cmap_init(d);
    if (d->chip->ddc && ddc_read_edid(d, d->edid) && d->edid.size() >= 128) {
        d->base.edid_data = d->edid.data(), d->base.edid_len = d->edid.size();
        d->edid_dpms = d->edid[0x18] & 0x20;
    }
    return !d->hung;
}

} // namespace fb::impact
