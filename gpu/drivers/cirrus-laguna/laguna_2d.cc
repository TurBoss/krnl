// Cirrus Logic CL-GD5465 (Laguna3D): fills and copies of the BitBLT engine in byte addresses of the tiled frame buffer
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// docs/cl-gd5465/2D-NOTES.md section 8: the engine addresses the frame buffer as y lines of the global pitch and x bytes.
// Surfaces of other pitches are runs of bytes, which go line by line, cut where a run crosses a line of the global pitch.

#include "drivers/cirrus-laguna/laguna.h"

namespace fb::laguna {

namespace {

bool inside(const LgDev* d, uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    return d->pitch && w && h && x + w <= d->pitch && uint64_t{y + h} * d->pitch <= d->vram;
}

// The engine has no right to left mode: overlapping copies to the right go in stripes as wide as the move, the rightmost
// first (DD 0xb00b65fa); moves down walk the lines from the last (BLTDEF BLITUP)
bool copy_op(LgDev* d, uint32_t dx, uint32_t dy, uint32_t sx, uint32_t sy, uint32_t w, uint32_t h) {
    const bool up = dy > sy && dy < sy + h;
    if (!queue(d, 11)) return false;
    if (d->bitmask != ~0u) w32(d->mmio, kBitMask, ~0u), d->bitmask = ~0u;
    w32(d->mmio, kDrawDef, kDbdCopy | (up ? kDbdBlitUp : 0u));
    w32(d->mmio, kOp0Mrdram, (up ? dy + h - 1 : dy) << 16 | dx);
    w32(d->mmio, kOp1Mrdram, (up ? sy + h - 1 : sy) << 16 | sx);
    w32(d->mmio, kMbltextEx, h << 16 | w);
    ++d->copies;
    return true;
}

} // namespace

// Colours and masks fill the 32 bits of the engine's registers; 24 bit pixels only where all their bytes are equal
bool replicate(uint32_t value, uint32_t cpp, uint32_t& out) {
    switch (cpp) {
    case 1: return out = (value & 0xffu) * 0x01010101u, true;
    case 2: return out = (value & 0xffffu) * 0x00010001u, true;
    case 4: return out = value, true;
    default: return out = (value & 0xffu) * 0x01010101u, (out & 0xffffffu) == (value & 0xffffffu);
    }
}

bool fill_rect(LgDev* d, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t pattern, uint32_t mask) {
    if (!inside(d, x, y, w, h) || !use_2d(d) || !queue(d, 11)) return false;
    if (mask != d->bitmask) w32(d->mmio, kBitMask, mask), d->bitmask = mask;
    w32(d->mmio, kDrawDef, kDbdFill);
    w32(d->mmio, kBgColor, pattern);
    w32(d->mmio, kOp0Mrdram, y << 16 | x);
    w32(d->mmio, kMbltextEx, h << 16 | w);
    ++d->fills;
    return true;
}

bool copy_rect(LgDev* d, uint32_t dx, uint32_t dy, uint32_t sx, uint32_t sy, uint32_t w, uint32_t h) {
    if (!inside(d, dx, dy, w, h) || !inside(d, sx, sy, w, h) || !use_2d(d)) return false;
    const bool overlap = dx < sx + w && sx < dx + w && dy < sy + h && sy < dy + h;
    if (!overlap || dx <= sx) return copy_op(d, dx, dy, sx, sy, w, h);
    const uint32_t step = dx - sx;
    for (uint32_t right = w; right;) {
        const uint32_t sw = right < step ? right : step;
        right -= sw;
        if (!copy_op(d, dx + right, dy, sx + right, sy, sw, h)) return false;
    }
    return true;
}

namespace {

// Byte ranges of the aperture as pieces within one line of the global pitch
template <typename F> bool runs(const LgDev* d, uint64_t at, uint32_t bytes, F&& piece) {
    while (bytes) {
        const uint32_t x = static_cast<uint32_t>(at % d->pitch), y = static_cast<uint32_t>(at / d->pitch);
        const uint32_t n = d->pitch - x < bytes ? d->pitch - x : bytes;
        if (!piece(x, y, n)) return false;
        at += n, bytes -= n;
    }
    return true;
}

bool usable(const LgDev* d, const Surf2d& s, uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    return d->pitch && w && h && (s.cpp == 1 || s.cpp == 2 || s.cpp == 3 || s.cpp == 4) && s.pitch && (x + w) * s.cpp <= s.pitch &&
           s.off + uint64_t{y + h - 1} * s.pitch + uint64_t{x + w} * s.cpp <= d->vram;
}

} // namespace

// Surfaces of the global pitch in one operation, others in runs; the plane mask register masks fills
bool fill_2d(LgDev* d, const Surf2d& s, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t value, uint32_t mask) {
    uint32_t pattern, planes;
    if (!usable(d, s, x, y, w, h) || !replicate(value, s.cpp, pattern) || !replicate(mask, s.cpp, planes)) return false;
    if (!planes) return true;
    const uint64_t at = s.off + uint64_t{y} * s.pitch + x * s.cpp;
    if (s.pitch == d->pitch)
        return fill_rect(d, static_cast<uint32_t>(at % d->pitch), static_cast<uint32_t>(at / d->pitch), w * s.cpp, h, pattern, planes);
    for (uint32_t j = 0; j < h; ++j)
        if (!runs(d, at + uint64_t{j} * s.pitch, w * s.cpp, [&](uint32_t px, uint32_t py, uint32_t n) { return fill_rect(d, px, py, n, 1, pattern, planes); }))
            return false;
    return true;
}

// Like memmove: rows and pieces from the end when the destination lies behind the source
bool copy_2d(LgDev* d, const Surf2d& dst, uint32_t dx, uint32_t dy, const Surf2d& src, uint32_t sx, uint32_t sy, uint32_t w, uint32_t h) {
    if (!usable(d, dst, dx, dy, w, h) || !usable(d, src, sx, sy, w, h) || dst.cpp != src.cpp) return false;
    const uint32_t cpp = dst.cpp, bytes = w * cpp;
    const uint64_t da = dst.off + uint64_t{dy} * dst.pitch + dx * cpp, sa = src.off + uint64_t{sy} * src.pitch + sx * cpp;
    if (dst.pitch == d->pitch && src.pitch == d->pitch)
        return copy_rect(d, static_cast<uint32_t>(da % d->pitch), static_cast<uint32_t>(da / d->pitch), static_cast<uint32_t>(sa % d->pitch),
                         static_cast<uint32_t>(sa / d->pitch), bytes, h);
    const bool back = da > sa;
    for (uint32_t i = 0; i < h; ++i) {
        const uint32_t j = back ? h - 1 - i : i;
        uint64_t to = da + uint64_t{j} * dst.pitch, from = sa + uint64_t{j} * src.pitch;
        // pieces where neither run crosses a line, from the end of the row when copying backwards
        uint32_t left = bytes;
        while (left) {
            const uint64_t t = back ? to + left : to, f = back ? from + left : from;
            uint32_t n;
            if (back) {
                const uint32_t tx = static_cast<uint32_t>((t - 1) % d->pitch) + 1, fx = static_cast<uint32_t>((f - 1) % d->pitch) + 1;
                n = left < tx ? left : tx, n = n < fx ? n : fx;
            } else {
                const uint32_t tx = d->pitch - static_cast<uint32_t>(t % d->pitch), fx = d->pitch - static_cast<uint32_t>(f % d->pitch);
                n = left < tx ? left : tx, n = n < fx ? n : fx;
            }
            const uint64_t pt = back ? t - n : t, pf = back ? f - n : f;
            if (!copy_rect(d, static_cast<uint32_t>(pt % d->pitch), static_cast<uint32_t>(pt / d->pitch), static_cast<uint32_t>(pf % d->pitch),
                           static_cast<uint32_t>(pf / d->pitch), n, 1))
                return false;
            left -= n;
            if (!back) to += n, from += n;
        }
    }
    return true;
}

namespace {

bool hw_fill_rect(FbDev* self, uint32_t off, uint32_t pitch_px, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t rgb) {
    const uint32_t cpp = (self->bpp + 7) / 8;
    return fill_2d(dev_of(self), {off, pitch_px * cpp, cpp}, x, y, w, h, rgb, ~0u);
}
bool hw_blit_2d(FbDev* self, uint32_t dst, uint32_t src, uint32_t pitch_px, uint32_t dx, uint32_t dy, uint32_t sx, uint32_t sy, uint32_t w, uint32_t h) {
    const uint32_t cpp = (self->bpp + 7) / 8;
    return copy_2d(dev_of(self), {dst, pitch_px * cpp, cpp}, dx, dy, {src, pitch_px * cpp, cpp}, sx, sy, w, h);
}
bool hw_clear_z16(FbDev* self, uint32_t off, uint32_t pitch_px, uint32_t w, uint32_t h, uint16_t z) {
    return fill_2d(dev_of(self), {off, pitch_px * 2, 2}, 0, 0, w, h, z, ~0u);
}
bool hw_fill_area(FbDev* self, const Area& a, uint32_t w, uint32_t h, uint32_t bytes, uint32_t pixel) {
    return fill_2d(dev_of(self), {a.off, a.pitch, bytes}, a.x, a.y, w, h, pixel, ~0u);
}
bool hw_copy_area(FbDev* self, const Area& dst, const Area& src, uint32_t w, uint32_t h, uint32_t bytes) {
    return copy_2d(dev_of(self), {dst.off, dst.pitch, bytes}, dst.x, dst.y, {src.off, src.pitch, bytes}, src.x, src.y, w, h);
}

} // namespace

void init_2d(FbDev& b) {
    b.hw_fill_rect = hw_fill_rect, b.hw_blit_2d = hw_blit_2d, b.hw_clear_z16 = hw_clear_z16;
    b.hw_fill_area = hw_fill_area, b.hw_copy_area = hw_copy_area;
}

} // namespace fb::laguna
