// 3dfx Voodoo2 blitter: solid fills and screen to screen copies of the screen
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// The screen is colour buffer 0, in 32x32 tiles at page 0; the CPU sees it in rows of 2048 bytes through the LFB.
// Areas there map to the tiled buffer, others stay with the CPU. Colour buffer b starts at page b times the video buffer
// offset. Commands go through the command FIFO (spec 5.93 to 5.104).

#include "drivers/3dfx-voodoo/voodoo_internal.h"

namespace fb::voodoo {

namespace {

// A rectangle of the screen in the LFB view: offset and pitch of the view, w x h inside the mode
bool on_screen(const VoodooDev* d, uint64_t off, uint32_t pitch, uint32_t bytes, uint32_t& x, uint32_t& y, uint32_t w, uint32_t h) {
    const SstState& s = d->sst;
    if (!is_cvg(d) || d->base.hw_lost || !s.mode.hdisplay || bytes != 2 || pitch != kSstLfbStride || off % 2u || !w || !h) return false;
    x += static_cast<uint32_t>(off % kSstLfbStride) / 2u, y += static_cast<uint32_t>(off / kSstLfbStride);
    return uint64_t{x} + w <= s.mode.hdisplay && uint64_t{y} + h <= s.mode.vdisplay;
}

} // namespace

bool sst_blt_fill(VoodooDev* d, uint32_t buf, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t pixel) {
    constexpr uint32_t n = 10;
    if (!ring_begin(d, Engine::k2d, n)) return false;
    const uint32_t c[n] = {pkt1(kCvgBltDstBase / 4u, 2, kChipFbi), buf * d->sst.mem_offset, d->sst.tiles << 16,
                           pkt1(kCvgBltDstXY / 4u, 4, kChipFbi), y << 16 | x, (h - 1u) << 16 | (w - 1u), kCvgBltRopCopy, pixel & 0xffffu,
                           pkt1(kCvgBltCommand / 4u, 1, kChipFbi), kCvgBltFill | kCvgBltDstTiled | kCvgBltGo};
    ring_write(d, c, n);
    return true;
}

// Between colour buffers; overlapping copies run from the far corner, which negative sizes select
bool sst_blt_copy(VoodooDev* d, uint32_t dbuf, uint32_t dx, uint32_t dy, uint32_t sbuf, uint32_t sx, uint32_t sy, uint32_t w, uint32_t h) {
    constexpr uint32_t n = 11;
    if (!ring_begin(d, Engine::k2d, n)) return false;
    const bool same = dbuf == sbuf, up = same && sy < dy, left = same && sy == dy && sx < dx;
    const uint32_t sw = left ? (1u - w) & 0xfffu : w - 1u, sh = up ? (1u - h) & 0xfffu : h - 1u;
    if (left) sx += w - 1u, dx += w - 1u;
    if (up) sy += h - 1u, dy += h - 1u;
    const uint32_t tiles = d->sst.tiles;
    const uint32_t c[n] = {pkt1(kCvgBltSrcBase / 4u, 3, kChipFbi), sbuf * d->sst.mem_offset, dbuf * d->sst.mem_offset, tiles | tiles << 16,
                           pkt1(kCvgBltSrcXY / 4u, 4, kChipFbi), sy << 16 | sx, dy << 16 | dx, sh << 16 | sw, kCvgBltRopCopy,
                           pkt1(kCvgBltCommand / 4u, 1, kChipFbi), kCvgBltScr2Scr | kCvgBltSrcTiled | kCvgBltDstTiled | kCvgBltGo};
    ring_write(d, c, n);
    return true;
}

bool sst_fill_area(FbDev* self, const Area& a, uint32_t w, uint32_t h, uint32_t bytes, uint32_t pixel) {
    VoodooDev* d = dev_of(self);
    uint32_t x = a.x, y = a.y;
    return on_screen(d, a.off, a.pitch, bytes, x, y, w, h) && sst_blt_fill(d, 0, x, y, w, h, pixel);
}

bool sst_copy_area(FbDev* self, const Area& a, const Area& b, uint32_t w, uint32_t h, uint32_t bytes) {
    VoodooDev* d = dev_of(self);
    uint32_t dx = a.x, dy = a.y, sx = b.x, sy = b.y;
    return on_screen(d, a.off, a.pitch, bytes, dx, dy, w, h) && on_screen(d, b.off, b.pitch, bytes, sx, sy, w, h) && sst_blt_copy(d, 0, dx, dy, 0, sx, sy, w, h);
}

// A client's 2D: the monitor to the Voodoo
bool sst_fill(FbDev* self, uint32_t dst, uint32_t pitch_px, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t px) {
    sst_relay_take(dev_of(self));
    return sst_fill_area(self, {dst, pitch_px * 2u, x, y}, w, h, 2, px);
}

bool sst_blit(FbDev* self, uint32_t dst, uint32_t src, uint32_t pitch_px, uint32_t dx, uint32_t dy, uint32_t sx, uint32_t sy, uint32_t w, uint32_t h) {
    sst_relay_take(dev_of(self));
    return sst_copy_area(self, {dst, pitch_px * 2u, dx, dy}, {src, pitch_px * 2u, sx, sy}, w, h, 2);
}

} // namespace fb::voodoo
