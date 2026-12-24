// intel-i740: the blitter through the low priority FIFO: solid fills and copies (xf86-video-i740 i740_accel.c)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// The blitter works at the depth of BITBLT_CNTL, set with the mode (8, 16 or 24 bpp, datasheet 290618-002 4.4.1); widths
// are in bytes, so copies of other pixel sizes work when a row is a whole number of its pixels. No colour expansion
// from the CPU: the X driver keeps it off because the engine locked up waiting for BLTDATA writes it had lost
// (i740_accel.c), and monochrome source with immediate data locks up at 24 bpp (specification update 290622-002,
// erratum 6), which has no Y decrement either (specification change 6).

#include "drivers/intel-i740/i740.h"

namespace fb::i740 {

namespace {

// BR00 to BR07, BR09, BR0A, then BR08 (I740SubsequentSolidFillRect); BR08 is rows << 16 | bytes
struct Blt {
    uint32_t br[11] = {};
};

bool emit(I740Dev* d, const Blt& b) {
    submit(d); // after the 3D work queued before
    if (!fifo_room(d, kPacketDwords)) return false;
    w32(d->mmio, kRegLpFifo, kCmdBltFull);
    for (uint32_t v : b.br) w32(d->mmio, kRegLpFifo, v);
    ++d->packets;
    return true;
}

uint32_t gcd(uint32_t a, uint32_t b) {
    while (b) {
        const uint32_t t = a % b;
        a = b, b = t;
    }
    return a;
}

// Rows in local memory, and the blitter's 13 bit pitch
bool area_ok(const I740Dev* d, uint32_t off, uint32_t pitch, uint32_t x, uint32_t y, uint32_t row_bytes, uint32_t h, uint32_t bytes) {
    if (!row_bytes || !h || !pitch || pitch > kMaxBlt || x * bytes + row_bytes > pitch) return false;
    const uint64_t end = off + uint64_t{y + h - 1u} * pitch + x * bytes + row_bytes;
    return end <= d->base.vram_bytes;
}

} // namespace

// The pixel's bytes must repeat with the blitter's pixel size: 0 or grey at any depth, 16 bit halves of 32 bit pixels
bool fill(I740Dev* d, uint32_t off, uint32_t pitch, uint32_t bytes, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t pixel) {
    const uint32_t e = d->ecpp, row = w * bytes;
    if (d->dead || bytes < 1u || bytes > 4u || row % e || !area_ok(d, off, pitch, x, y, row, h, bytes)) return false;
    const uint32_t g = gcd(bytes, e);
    for (uint32_t i = g; i < bytes; ++i)
        if ((pixel >> 8 * i & 0xffu) != (pixel >> 8 * (i % g) & 0xffu)) return false;
    uint32_t color = 0;
    for (uint32_t i = 0; i < e; ++i) color |= (pixel >> 8 * (i % g) & 0xffu) << 8 * i;
    Blt b;
    b.br[0] = pitch << 16 | pitch, b.br[1] = color, b.br[4] = kBr04SolidPat | kBr04PatMono | kRopPat;
    const uint32_t start = off + y * pitch + x * bytes;
    for (uint32_t r = 0; r < h; r += kMaxBlt) { // rows within the pitch are within 13 bits
        const uint32_t n = h - r < kMaxBlt ? h - r : kMaxBlt;
        b.br[7] = start + r * pitch;
        b.br[10] = n << 16 | row;
        if (!emit(d, b)) return false;
    }
    ++d->fills;
    return true;
}

// In one surface the copy runs against the move as XAA's directions; other surfaces that overlap are refused
bool copy(I740Dev* d, uint32_t dst, uint32_t dpitch, uint32_t dx, uint32_t dy, uint32_t src, uint32_t spitch, uint32_t sx, uint32_t sy,
          uint32_t w, uint32_t h, uint32_t bytes) {
    const uint32_t row = w * bytes;
    if (d->dead || bytes < 1u || bytes > 4u || row % d->ecpp || !area_ok(d, dst, dpitch, dx, dy, row, h, bytes) ||
        !area_ok(d, src, spitch, sx, sy, row, h, bytes))
        return false;
    const bool same = dst == src && dpitch == spitch;
    if (!same) {
        const uint64_t d0 = dst + uint64_t{dy} * dpitch + dx * bytes, d1 = dst + uint64_t{dy + h - 1u} * dpitch + dx * bytes + row;
        const uint64_t s0 = src + uint64_t{sy} * spitch + sx * bytes, s1 = src + uint64_t{sy + h - 1u} * spitch + sx * bytes + row;
        if (d0 < s1 && s0 < d1) return false;
    }
    const bool up = same && sy < dy, rtl = same && sx < dx;
    Blt b;
    b.br[0] = dpitch << 16 | spitch;
    b.br[4] = kRopSrc | (up ? kBr04BotToTop : 0u) | (rtl ? kBr04RightToLeft : 0u);
    for (uint32_t done = 0; done < h;) {
        const uint32_t n = h - done < kMaxBlt ? h - done : kMaxBlt;
        const uint32_t r = up ? h - done - n : done; // bottom chunks first when copying downwards
        const uint32_t last_row = up ? n - 1u : 0u, at = rtl ? row - 1u : 0u;
        b.br[6] = src + (sy + r + last_row) * spitch + sx * bytes + at;
        b.br[7] = dst + (dy + r + last_row) * dpitch + dx * bytes + at;
        b.br[10] = n << 16 | row;
        if (!emit(d, b)) return false;
        done += n;
    }
    ++d->copies;
    return true;
}

namespace {

uint32_t screen_cpp(const FbDev* b) { return b->bpp / 8u; }

bool hw_fill_rect(FbDev* self, uint32_t off, uint32_t pitch_px, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t rgb) {
    const uint32_t cpp = screen_cpp(self);
    return fill(dev_of(self), off, pitch_px * cpp, cpp, x, y, w, h, rgb);
}

bool hw_blit_2d(FbDev* self, uint32_t dst, uint32_t src, uint32_t pitch_px, uint32_t dx, uint32_t dy, uint32_t sx, uint32_t sy, uint32_t w,
                uint32_t h) {
    const uint32_t cpp = screen_cpp(self);
    return copy(dev_of(self), dst, pitch_px * cpp, dx, dy, src, pitch_px * cpp, sx, sy, w, h, cpp);
}

bool hw_fill_area(FbDev* self, const Area& a, uint32_t w, uint32_t h, uint32_t bytes, uint32_t pixel) {
    if ((bytes != 1u && bytes != 2u && bytes != 4u) || a.off > 0xffffffffu) return false;
    return fill(dev_of(self), static_cast<uint32_t>(a.off), a.pitch, bytes, a.x, a.y, w, h, pixel);
}

bool hw_copy_area(FbDev* self, const Area& dst, const Area& src, uint32_t w, uint32_t h, uint32_t bytes) {
    if ((bytes != 1u && bytes != 2u && bytes != 4u) || dst.off > 0xffffffffu || src.off > 0xffffffffu) return false;
    return copy(dev_of(self), static_cast<uint32_t>(dst.off), dst.pitch, dst.x, dst.y, static_cast<uint32_t>(src.off), src.pitch, src.x, src.y,
                w, h, bytes);
}

} // namespace

void init_2d(I740Dev* d) {
    FbDev& b = d->base;
    b.hw_fill_rect = hw_fill_rect, b.hw_blit_2d = hw_blit_2d, b.hw_fill_area = hw_fill_area, b.hw_copy_area = hw_copy_area;
}

} // namespace fb::i740
