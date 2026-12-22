// intel-i810: the blitter on the LP ring: solid fills, copies and colour expansion from the ring
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/intel-i810/i810_internal.h"

namespace fb::i810 {

namespace {

constexpr uint32_t kRopPat = 0xf0, kRopSrc = 0xcc, kMonoDwords = 248;

// Pixel depth of the engine for this operation (BR13 dynamic colour depth, i810fb), else BITBLT_CNTL
uint32_t depth_bits(uint32_t cpp) { return kBr13DynColor | (cpp == 1 ? 0u : cpp == 2 ? 1u : 2u) << 24; }

bool rect_ok(const I810Dev* d, uint32_t off, uint32_t pitch, uint32_t cpp, uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    if (!w || !h || !pitch || pitch > kMaxBltPitch || pitch % cpp || (x + w) * cpp > pitch) return false;
    return mapped(d, off + uint64_t{y} * pitch + x * cpp, uint64_t{h - 1u} * pitch + w * cpp);
}

void emit_copy(I810Dev* d, uint32_t dst, uint32_t dpitch, uint32_t src, uint32_t spitch, uint32_t cpp, uint32_t sx, uint32_t sy,
               uint32_t dx, uint32_t dy, uint32_t w, uint32_t h, bool up, bool rtl) {
    uint32_t so = up ? (sy + h - 1u) * spitch : sy * spitch, dof = up ? (dy + h - 1u) * dpitch : dy * dpitch;
    so += rtl ? (sx + w) * cpp - 1u : sx * cpp, dof += rtl ? (dx + w) * cpp - 1u : dx * cpp;
    const uint32_t dp = up ? (0u - dpitch) & 0xffffu : dpitch, sp = up ? (0u - spitch) & 0xffffu : spitch;
    if (!ring_begin(d, 6)) return;
    ring_put(d, kBlt | kBltSrcCopy | 4u);
    ring_put(d, depth_bits(cpp) | kRopSrc << 16 | dp | (rtl ? kBr13Rtl : 0u));
    ring_put(d, h << 16 | w * cpp);
    ring_put(d, dst + dof);
    ring_put(d, sp);
    ring_put(d, src + so);
}

} // namespace

bool fill(I810Dev* d, uint32_t off, uint32_t pitch, uint32_t cpp, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t pixel) {
    if (cpp == 4) { // the engine stops at 24 bpp: equal halves fill as 16 bpp
        if ((pixel >> 16) != (pixel & 0xffffu)) return false;
        cpp = 2, x *= 2u, w *= 2u, pixel &= 0xffffu;
    }
    if (cpp < 1u || cpp > 3u || d->base.hw_lost || !rect_ok(d, off, pitch, cpp, x, y, w, h)) return false;
    use_engine(d, I810Dev::Engine::k2d);
    for (uint32_t row = 0; row < h; row += kMaxBltDim) {
        const uint32_t n = h - row < kMaxBltDim ? h - row : kMaxBltDim;
        if (!ring_begin(d, 6)) return false;
        ring_put(d, kBlt | kBltColor | 3u);
        ring_put(d, kBr13Solid | depth_bits(cpp) | kRopPat << 16 | pitch);
        ring_put(d, n << 16 | w * cpp);
        ring_put(d, off + (y + row) * pitch + x * cpp);
        ring_put(d, pixel);
        ring_put(d, kMiNoop);
    }
    return true;
}

// Inside one surface the copy runs against the move (XAA directions); the blitter fails on rows close below the
// source with the plain direction, there it copies strips of 8 pixels (I810_MWIDTH of the X driver)
bool copy(I810Dev* d, uint32_t dst, uint32_t dpitch, uint32_t dx, uint32_t dy, uint32_t src, uint32_t spitch, uint32_t sx, uint32_t sy,
          uint32_t w, uint32_t h, uint32_t cpp) {
    if (cpp == 4) cpp = 2, dx *= 2u, sx *= 2u, w *= 2u;
    if (cpp < 1u || cpp > 3u || d->base.hw_lost || !rect_ok(d, dst, dpitch, cpp, dx, dy, w, h) || !rect_ok(d, src, spitch, cpp, sx, sy, w, h))
        return false;
    const bool same = dst == src && dpitch == spitch;
    if (!same) { // other surfaces in the same memory: no order helps
        const uint64_t d0 = dst + uint64_t{dy} * dpitch + dx * cpp, d1 = dst + uint64_t{dy + h - 1u} * dpitch + (dx + w) * cpp;
        const uint64_t s0 = src + uint64_t{sy} * spitch + sx * cpp, s1 = src + uint64_t{sy + h - 1u} * spitch + (sx + w) * cpp;
        if (d0 < s1 && s0 < d1) return false;
    }
    const bool up = same && sy < dy, rtl = same && sx < dx; // as XAA: right to left whenever the copy moves right
    uint32_t strip = w;
    if (same && !rtl && dy >= sy && dy - sy < 3u && int64_t{dx} - sx <= int64_t{w} + kOverlapStrip && w > kOverlapStrip) strip = kOverlapStrip;
    use_engine(d, I810Dev::Engine::k2d);
    for (uint32_t done_rows = 0; done_rows < h;) {
        const uint32_t n = h - done_rows < kMaxBltDim ? h - done_rows : kMaxBltDim;
        const uint32_t ry = up ? h - done_rows - n : done_rows; // bottom chunks first when copying upwards
        for (uint32_t left = w; left;) {
            const uint32_t cw = left < strip ? left : strip;
            const uint32_t at = w - left;
            const uint32_t cx = rtl ? left - cw : at; // right to left: the rightmost strip first
            emit_copy(d, dst, dpitch, src, spitch, cpp, sx + cx, sy + ry, dx + cx, dy + ry, cw, n, up, rtl);
            left -= cw;
        }
        done_rows += n;
    }
    return !d->base.hw_lost;
}

// Rows of w/8 bytes, MSB first; the ring takes them as rows padded to 2 bytes, packets padded to 8 bytes (i810fb)
bool mono(I810Dev* d, uint32_t off, uint32_t pitch, uint32_t cpp, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t fg, uint32_t bg,
          const uint8_t* bits, size_t len) {
    const uint32_t row = w / 8u, padded = (row + 1u) & ~1u;
    if (!bits || (w & 7u) || cpp < 1u || cpp > 3u || len < size_t{row} * h || padded * 1u > kMonoDwords * 4u || d->base.hw_lost ||
        !rect_ok(d, off, pitch, cpp, x, y, w, h))
        return false;
    use_engine(d, I810Dev::Engine::k2d);
    const uint32_t rows_per = kMonoDwords * 4u / padded;
    for (uint32_t r0 = 0; r0 < h; r0 += rows_per) {
        const uint32_t n = h - r0 < rows_per ? h - r0 : rows_per;
        const uint32_t dw = (padded * n + 7u) / 8u * 2u;
        if (!ring_begin(d, 6u + dw)) return false;
        ring_put(d, kBlt | kBltMonoImm | (4u + dw));
        ring_put(d, depth_bits(cpp) | kRopSrc << 16 | pitch);
        ring_put(d, n << 16 | w * cpp);
        ring_put(d, off + (y + r0) * pitch + x * cpp);
        ring_put(d, bg);
        ring_put(d, fg);
        uint32_t word = 0, k = 0, put = 0;
        for (uint32_t r = 0; r < n; ++r)
            for (uint32_t b = 0; b < padded; ++b) {
                const uint8_t v = b < row ? bits[size_t{r0 + r} * row + b] : 0u;
                word |= uint32_t{v} << (8u * k); // bytes in stream order, the first in the low byte
                if (++k == 4u) ring_put(d, word), word = 0, k = 0, ++put;
            }
        if (k) ring_put(d, word), ++put;
        for (; put < dw; ++put) ring_put(d, 0);
    }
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

bool hw_blit_mono1bpp(FbDev* self, uint32_t off, uint32_t pitch_px, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t fg, uint32_t bg,
                      const uint8_t* bits, size_t len) {
    const uint32_t cpp = screen_cpp(self);
    return mono(dev_of(self), off, pitch_px * cpp, cpp, x, y, w, h, fg, bg, bits, len);
}

bool hw_fill_area(FbDev* self, const Area& a, uint32_t w, uint32_t h, uint32_t bytes, uint32_t pixel) {
    if (bytes != 1u && bytes != 2u && bytes != 4u) return false;
    return fill(dev_of(self), static_cast<uint32_t>(a.off), a.pitch, bytes, a.x, a.y, w, h, pixel);
}

bool hw_copy_area(FbDev* self, const Area& dst, const Area& src, uint32_t w, uint32_t h, uint32_t bytes) {
    if ((bytes != 1u && bytes != 2u && bytes != 4u) || dst.off >= kGttSpace || src.off >= kGttSpace) return false;
    return copy(dev_of(self), static_cast<uint32_t>(dst.off), dst.pitch, dst.x, dst.y, static_cast<uint32_t>(src.off), src.pitch, src.x, src.y,
                w, h, bytes);
}

} // namespace

void init_2d(I810Dev* d) {
    FbDev& b = d->base;
    b.hw_fill_rect = hw_fill_rect, b.hw_blit_2d = hw_blit_2d, b.hw_blit_mono1bpp = hw_blit_mono1bpp;
    b.hw_fill_area = hw_fill_area, b.hw_copy_area = hw_copy_area;
}

} // namespace fb::i810
