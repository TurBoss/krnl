// Sun FFB/AFB display: BT9068/BT498 DAC, window ID lookup and buffer flips, cursor, the boot PROM's mode
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "abi/cursor.h"
#include "drivers/sun-ffb/ffb_internal.h"

namespace fb::ffb {

uint32_t dac_rd(const FfbDev& d, uint32_t reg) {
    wr(dac(d) + kDacType, reg);
    return rd(dac(d) + kDacValue);
}

void dac_wr(const FfbDev& d, uint32_t reg, uint32_t v) {
    wr(dac(d) + kDacType, reg);
    wr(dac(d) + kDacValue, v);
}

namespace {

void cur_wr(const FfbDev& d, uint32_t reg, uint32_t v) {
    wr(dac(d) + kDacType2, reg);
    wr(dac(d) + kDacValue2, v);
}

uint32_t wlut_db(const FfbDev& d) { return d.pac2 ? kDacPac2WlutDb : kDacPac1WlutDb; }

// The active and the shadow entry at once, like the DRI1 fast swap: not synchronized to the vertical blank
void wlut_write(const FfbDev& d, uint32_t wid, uint32_t v) {
    dac_wr(d, (d.pac2 ? kDacPac2Apwlut : kDacPac1Apwlut) + wid, v);
    dac_wr(d, (d.pac2 ? kDacPac2Spwlut : kDacPac1Spwlut) + wid, v);
}

void cursor_enable(const FfbDev& d, bool on) {
    uint32_t v = on ? 0u : kDacCurCtrlP0 | kDacCurCtrlP1;
    if (d.inv_cursor) v ^= kDacCurCtrlP0 | kDacCurCtrlP1; // PAC1 before manufacturing revision 3
    cur_wr(d, kDacCurCtrl, v);
}

// Both planes, shifted left and up for positions beyond the top left corner as the X driver does
void cursor_load(FfbDev& d, uint32_t xs, uint32_t ys) {
    if (xs == d.cur_shift_x && ys == d.cur_shift_y) return;
    d.cur_shift_x = xs, d.cur_shift_y = ys;
    wr(dac(d) + kDacType2, kDacCurBitmap0);
    for (uint32_t p = 0; p < 2; ++p)
        for (uint32_t r = 0; r < 64; ++r) {
            const uint32_t sr = r + ys;
            const uint64_t v = sr < 64 && xs < 64 ? (uint64_t{d.cur_bits[p][sr * 2u]} << 32 | d.cur_bits[p][sr * 2u + 1u]) << xs : 0u;
            wr(dac(d) + kDacValue2, static_cast<uint32_t>(v >> 32));
            wr(dac(d) + kDacValue2, static_cast<uint32_t>(v));
        }
}

bool hw_cursor_set(FbDev* self, const uint32_t* argb, uint32_t hot_x, uint32_t hot_y) {
    FfbDev& d = dev_of(self);
    if (!argb) return false;
    for (uint32_t y = 0; y < 64; ++y)
        for (uint32_t w = 0; w < 2; ++w) {
            uint32_t p0 = 0, p1 = 0;
            for (uint32_t b = 0; b < 32; ++b) {
                const uint8_t k = abi::cursor::classify_argb(argb[y * 64u + w * 32u + b]);
                p0 |= (k == 2u ? 1u : 0u) << (31u - b); // colour 2 (white) over colour 1 (black)
                p1 |= (k ? 1u : 0u) << (31u - b);
            }
            d.cur_bits[0][y * 2u + w] = p0, d.cur_bits[1][y * 2u + w] = p1;
        }
    d.cur_hot_x = static_cast<int32_t>(hot_x < 64 ? hot_x : 0), d.cur_hot_y = static_cast<int32_t>(hot_y < 64 ? hot_y : 0);
    d.cur_shift_x = d.cur_shift_y = ~0u;
    cursor_load(d, 0, 0);
    wr(dac(d) + kDacType2, kDacCurColor1);
    wr(dac(d) + kDacValue2, 0x000000u);
    wr(dac(d) + kDacValue2, 0xffffffu);
    d.cur_ready = true;
    return true;
}

bool hw_cursor_move(FbDev* self, int32_t x, int32_t y, bool visible) {
    FfbDev& d = dev_of(self);
    if (!d.cur_ready) return false;
    x -= d.cur_hot_x, y -= d.cur_hot_y;
    if (!visible || x <= -64 || y <= -64) {
        cursor_enable(d, false);
        return true;
    }
    cursor_load(d, x < 0 ? static_cast<uint32_t>(-x) : 0u, y < 0 ? static_cast<uint32_t>(-y) : 0u);
    cur_wr(d, kDacCurPos, static_cast<uint32_t>(y < 0 ? 0 : y) << 16 | static_cast<uint32_t>(x < 0 ? 0 : x));
    cursor_enable(d, true);
    return true;
}

bool hw_set_scanout(FbDev* self, uint32_t off, bool) {
    FfbDev& d = dev_of(self);
    if (off == 0) return show_plane(d, 0);
    if (off == kVramB && (d.caps & kCapDouble)) return show_plane(d, 1);
    return false;
}

// The mode the boot PROM set; the PLL and timing generator programming is not documented (docs/FFB.md)
void hw_get_modes(FbDev* self, gpu::Vec<abi::DrmModeInfo>& out) {
    abi::DrmModeInfo m{};
    m.width = self->width, m.height = self->height;
    m.flags = abi::kDrmModeFlagPreferred | abi::kDrmModeFlagCurrent;
    (void)out.push(m);
}

bool hw_set_mode(FbDev* self, uint32_t w, uint32_t h, uint32_t depth) {
    return w == self->width && h == self->height && depth == 32;
}

void hw_status(FbDev* self, gpu::Vec<char>& out) {
    FfbDev& d = dev_of(self);
    auto num = [&](const char* k, uint64_t v) {
        for (const char* p = k; *p; ++p) (void)out.push(*p);
        char t[24];
        uint32_t n = 0;
        do t[n++] = static_cast<char>('0' + v % 10); while (v /= 10);
        while (n) (void)out.push(t[--n]);
    };
    num(" wid=", d.wid), num(" shows=", d.shows_b ? 1u : 0u), num(" tris=", d.n_tris), num(" fills=", d.n_fills);
    num(" fast_fills=", d.n_fast), num(" vscrolls=", d.n_copies), num(" sfb_copies=", d.n_cpu_copies), num(" flips=", d.n_flips);
    num(" clears=", d.n_clears), num(" timeouts=", d.lost), num(" tgen_vbnp=", dac_rd(d, kDacVbnp)), num(" tgen_hbnp=", dac_rd(d, kDacHbnp));
}

} // namespace

bool show_plane(FfbDev& d, uint32_t plane) {
    const uint32_t v = plane ? d.wlut | wlut_db(d) : d.wlut & ~wlut_db(d);
    if (plane == (d.shows_b ? 1u : 0u) && v == d.wlut) return true;
    // the raster writes ahead of the flip must have landed
    if (accel(d) && !wait_idle(d)) return false;
    wlut_write(d, d.wid, v);
    d.wlut = v, d.shows_b = plane != 0;
    ++d.n_flips;
    return true;
}

// Combined window mode without overlay as the X driver, the screen's window ID as direct 24-bit truecolor on buffer A,
// the cursor off and the video on
bool dac_init(FfbDev& d) {
    const uint32_t did = dac_rd(d, kDacDid);
    d.dac_rev = did >> 28, d.dac_pnum = did >> 12 & 0xffff;
    d.dac_mrev = dac_rd(d, kDacUctrl) >> 8 & 0xf;
    d.pac2 = afb(d) || d.dac_pnum == kDacPnumPac2;
    d.inv_cursor = !d.pac2 && d.dac_mrev < 3;
    d.num_wids = d.pac2 ? 64u : 32u;
    uint32_t uctrl = dac_rd(d, kDacUctrl);
    uctrl &= ~(kDacUctrlWmode | kDacUctrlOvEnab);
    dac_wr(d, kDacUctrl, uctrl);
    cursor_enable(d, false);
    dac_wr(d, kDacTgen, dac_rd(d, kDacTgen) | kDacTgenVide);
    d.wlut = d.pac2 ? kDacPac2WlutDepth : kDacPac1Wlut24Nt;
    wlut_write(d, d.wid, d.wlut);
    d.shows_b = false;
    return true;
}

void init_display(FbDev& b) {
    b.hw_set_scanout = hw_set_scanout;
    b.hw_get_modes = hw_get_modes;
    b.hw_set_mode = hw_set_mode;
    b.hw_cursor_set = hw_cursor_set;
    b.hw_cursor_move = hw_cursor_move;
    b.hw_cursor = true;
    b.hw_status = hw_status;
}

} // namespace fb::ffb
