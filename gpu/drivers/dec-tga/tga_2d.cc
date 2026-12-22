// DEC TGA / TGA2: block fills and copy mode copies
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/dec-tga/tga_internal.h"

namespace fb::tga {

namespace {

bool inside(const TgaDev* d, uint32_t off, uint32_t pitch, uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    return w && h && pitch && (x + w) * d->cpp <= pitch && !(off % d->cpp) && !(pitch % d->cpp) &&
           uint64_t{off} + uint64_t{y + h - 1} * pitch + uint64_t{x + w} * d->cpp <= d->vram;
}

// One mask of a copy: TGA2 takes it as a store into video memory, TGA through the address and continue registers
void copy_store(TgaDev* d, uint32_t addr, uint32_t mask) {
    if (d->tga2) return w32(fb_base(d), addr, mask);
    reg_w(d, kAddress, addr);
    reg_w(d, kContinue, mask);
}

struct Copy {
    TgaDev* d;
    uint32_t cpp, cando, shift;
};

// TGACopyLineForwards of the X driver: per chunk the pixel shift, the source mask at the 8 byte aligned source and the
// destination mask at the aligned destination; a destination less aligned than its source primes the residue with a
// store 8 bytes before it
void line_forward(Copy& c, uint32_t src, uint32_t dst, uint32_t w) {
    TgaDev* d = c.d;
    if (dst < 8 && (dst & 7u) < (src & 7u)) { // that store would be below video memory: the CPU copies up to the next group
        const uint32_t k = 8 - dst < w * c.cpp ? 8 - dst : w * c.cpp;
        reg_w(d, kMode, kModeSimple | bpp_bits(d));
        reg_w(d, kPlanemask, ~0u);
        if (!wait_idle(d)) return;
        for (uint32_t i = 0; i < k; ++i) {
            const uint32_t s = r32(fb_base(d), (src + i) & ~3u) >> (8 * ((src + i) & 3)) & 0xffu, at = (dst + i) & ~3u, sh = 8 * ((dst + i) & 3);
            w32(fb_base(d), at, (r32(fb_base(d), at) & ~(0xffu << sh)) | s << sh);
        }
        reg_w(d, kMode, kModeCopy | bpp_bits(d));
        w -= k / c.cpp, src += k, dst += k;
    }
    const uint32_t all = c.cando == 32 ? ~0u : 0xffffu;
    for (uint32_t done = 0; done < w;) {
        uint32_t ms = all, md = w - done >= c.cando ? all : all >> (c.cando - (w - done)), shift;
        const uint32_t sa = src & 7u, da = dst & 7u;
        src -= sa, dst -= da;
        ms = ms << sa / c.cpp & all, md = md << da / c.cpp & all;
        if (da >= sa) {
            shift = da - sa;
        } else {
            shift = 8 - (sa - da);
            dst -= 8;
            md = md << (8 / c.cpp) & all;
        }
        if (shift != c.shift) reg_w(d, kPixelshift, shift), c.shift = shift;
        copy_store(d, src, ms);
        copy_store(d, dst, md);
        src += (c.cando - shift / c.cpp) * c.cpp;
        dst += c.cando * c.cpp;
        done += c.cando - da / c.cpp - (da < sa ? 8 / c.cpp : 0);
    }
}

// Right to left for a destination overlapping its source on the right: segments from the end, each one forward step that
// starts 8 byte aligned in the destination, so none reads pixels an earlier one wrote
void line_backward(Copy& c, uint32_t src, uint32_t dst, uint32_t w) {
    const uint32_t unit = 8 / c.cpp, seg = c.cando - unit, sp = src / c.cpp, dp = dst / c.cpp;
    const uint32_t sa = sp % unit, da = dp % unit, one = c.cando - da - (da < sa ? unit : 0);
    for (uint32_t end = w; end;) {
        if (end <= one) return line_forward(c, src, dst, end);
        uint32_t start = end > seg + 1 ? end - seg : 1;
        start += (unit - (dp + start) % unit) % unit;
        line_forward(c, src + start * c.cpp, dst + start * c.cpp, end - start);
        end = start;
    }
}

} // namespace

// Block fill as the X driver and tgafb do it: block colours, all ones data, then per line the address and the pixel count
// less one, at most 2048 pixels
bool fill_2d(TgaDev* d, uint32_t off, uint32_t pitch, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t value, uint32_t mask) {
    if (d->dead || !inside(d, off, pitch, x, y, w, h)) return false;
    if (d->cpp == 1) value = (value & 0xffu) * 0x01010101u, mask = (mask & 0xffu) * 0x01010101u;
    if (!mask) return true;
    for (uint32_t i = 0; i < (d->cpp == 4 ? 8u : 2u); ++i) reg_w(d, block_color(i), value);
    reg_w(d, kData, ~0u);
    reg_w(d, kRasterop, kRopCopy | (d->cpp == 4 ? kRopBpp24 : 0u));
    reg_w(d, kMode, kModeBlockFill | bpp_bits(d));
    reg_w(d, kPlanemask, mask);
    uint32_t row = off + y * pitch + x * d->cpp;
    for (uint32_t j = 0; j < h; ++j, row += pitch)
        for (uint32_t k = 0; k < w; k += kMaxCoord) {
            reg_w(d, kAddress, row + k * d->cpp);
            reg_w(d, kContinue, (w - k < kMaxCoord ? w - k : kMaxCoord) - 1);
        }
    simple_mode(d);
    ++d->fills;
    return true;
}

// Copies of board pixels; overlapping ones in one surface run bottom up or right to left as memmove needs
bool copy_2d(TgaDev* d, uint32_t doff, uint32_t dpitch, uint32_t dx, uint32_t dy, uint32_t soff, uint32_t spitch, uint32_t sx, uint32_t sy,
             uint32_t w, uint32_t h) {
    if (d->dead || !inside(d, doff, dpitch, dx, dy, w, h) || !inside(d, soff, spitch, sx, sy, w, h)) return false;
    const uint32_t dst = doff + dy * dpitch + dx * d->cpp, src = soff + sy * spitch + sx * d->cpp;
    // 16 pixel masks at 32 bpp on TGA and TGA2 before revision 0x21
    Copy c{d, d->cpp, d->cpp == 4 && (!d->tga2 || d->revision < 0x21) ? 16u : 32u, ~0u};
    const bool up = dst > src && dpitch == spitch, back = dst > src && dst < src + w * d->cpp;
    reg_w(d, kMode, kModeCopy | bpp_bits(d));
    reg_w(d, kRasterop, kRopCopy | (d->cpp == 4 ? kRopBpp24 : 0u));
    reg_w(d, kPlanemask, ~0u);
    for (uint32_t i = 0; i < h && !d->dead; ++i) {
        const uint32_t l = up ? h - 1 - i : i, ls = src + l * spitch, ld = dst + l * dpitch;
        if (back) line_backward(c, ls, ld, w);
        else line_forward(c, ls, ld, w);
    }
    simple_mode(d);
    ++d->copies;
    return !d->dead;
}

namespace {

bool hw_fill_rect(FbDev* self, uint32_t off, uint32_t pitch_px, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t rgb) {
    TgaDev* d = dev_of(self);
    return fill_2d(d, off, pitch_px * d->cpp, x, y, w, h, rgb, ~0u);
}
bool hw_blit_2d(FbDev* self, uint32_t dst, uint32_t src, uint32_t pitch_px, uint32_t dx, uint32_t dy, uint32_t sx, uint32_t sy, uint32_t w, uint32_t h) {
    TgaDev* d = dev_of(self);
    return copy_2d(d, dst, pitch_px * d->cpp, dx, dy, src, pitch_px * d->cpp, sx, sy, w, h);
}
bool hw_fill_area(FbDev* self, const Area& a, uint32_t w, uint32_t h, uint32_t bytes, uint32_t pixel) {
    TgaDev* d = dev_of(self);
    if (bytes != d->cpp || a.off > UINT32_MAX) return false;
    return fill_2d(d, static_cast<uint32_t>(a.off), a.pitch, a.x, a.y, w, h, pixel, ~0u);
}
bool hw_copy_area(FbDev* self, const Area& dst, const Area& src, uint32_t w, uint32_t h, uint32_t bytes) {
    TgaDev* d = dev_of(self);
    if (bytes != d->cpp || dst.off > UINT32_MAX || src.off > UINT32_MAX) return false;
    // memmove semantics only within one surface
    const uint64_t d0 = dst.off + uint64_t{dst.y} * dst.pitch, d1 = dst.off + uint64_t{dst.y + h} * dst.pitch;
    const uint64_t s0 = src.off + uint64_t{src.y} * src.pitch, s1 = src.off + uint64_t{src.y + h} * src.pitch;
    if ((dst.off != src.off || dst.pitch != src.pitch) && d0 < s1 && s0 < d1) return false;
    return copy_2d(d, static_cast<uint32_t>(dst.off), dst.pitch, dst.x, dst.y, static_cast<uint32_t>(src.off), src.pitch, src.x, src.y, w, h);
}

} // namespace

void init_2d(FbDev& b) {
    b.hw_fill_rect = hw_fill_rect, b.hw_blit_2d = hw_blit_2d;
    b.hw_fill_area = hw_fill_area, b.hw_copy_area = hw_copy_area;
}

} // namespace fb::tga
