// NVIDIA RIVA TNT to GeForce4 (NV04-NV2x): 2D fills of the GDI rectangle object and copies of the image blit
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/nv-riva/riva_internal.h"

namespace fb::riva {

namespace {

constexpr uint32_t kAlign = 64, kMaxXY = 16383;

uint32_t surf_format(uint32_t cpp) { return cpp == 4 ? kS2Y32 : cpp == 2 ? kS2R5G6B5 : kS2Y8; }
uint32_t color_format(uint32_t cpp) { return cpp == 2 ? kColorA16R5G6B5 : kColorA8R8G8B8; }
uint32_t all_bits(uint32_t cpp) { return cpp == 4 ? ~0u : (1u << (8 * cpp)) - 1u; }

bool usable(RivaDev* d, const Target2d& t, uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    if (d->dead || !w || !h || (t.cpp != 1 && t.cpp != 2 && t.cpp != 4) || t.off % t.cpp || !t.pitch || t.pitch % kAlign || t.pitch > 0xffc0) return false;
    const uint32_t sx = (t.off & (kAlign - 1)) / t.cpp;
    return sx + x + w <= kMaxXY && y + h <= kMaxXY &&
           uint64_t{t.off} + uint64_t{y + h - 1} * t.pitch + (x + w) * t.cpp <= vram_usable(d);
}

// The surfaces and formats of a 2D operation, sent when they changed
void surfaces(RivaDev* d, const Target2d& dst, const Target2d& src, uint32_t mask) {
    const uint32_t s[4] = {surf_format(dst.cpp), dst.pitch << 16 | src.pitch, src.off & ~(kAlign - 1), dst.off & ~(kAlign - 1)};
    if (!d->surf2d_valid || __builtin_memcmp(s, d->surf2d, sizeof(s))) {
        push(d, kScSurf2d, kS2Format, s, 4);
        __builtin_memcpy(d->surf2d, s, sizeof(s)), d->surf2d_valid = true;
    }
    const uint32_t cf = color_format(dst.cpp), pat = mask | ~all_bits(dst.cpp);
    if (d->pat_fmt != cf) push1(d, kScPattern, kPatColorFmt, cf), d->pat_fmt = cf;
    if (d->pat_color1 != pat) push1(d, kScPattern, kPatColor0 + 4, pat), d->pat_color1 = pat;
}

} // namespace

// The user clip rectangle: the 3D scissor (the 2D objects are made without user clip)
void set_clip(RivaDev* d, uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    const uint32_t pt = y << 16 | x, sz = h << 16 | w;
    if (d->clip == pt && d->clip_size == sz) return;
    const uint32_t v[2] = {pt, sz};
    push(d, kScClip, kClipPoint, v, 2);
    d->clip = pt, d->clip_size = sz;
}

// The pattern of COLOR1 = mask with the raster operation 0xca writes value where the mask has ones
bool fill_2d(RivaDev* d, const Target2d& t, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t value, uint32_t mask) {
    if (!usable(d, t, x, y, w, h)) return false;
    const uint32_t all = all_bits(t.cpp);
    if (!(mask &= all)) return true;
    x += (t.off & (kAlign - 1)) / t.cpp;
    surfaces(d, t, t, mask);
    const uint32_t cf = color_format(t.cpp);
    if (d->gdi_fmt != cf) push1(d, kScGdi, kGdiColorFmt, cf), d->gdi_fmt = cf;
    push1(d, kScGdi, kGdiColor1, value & all);
    const uint32_t r[2] = {x << 16 | y, w << 16 | h};
    push(d, kScGdi, kGdiRect, r, 2);
    push_kick(d);
    ++d->fills;
    return true;
}

// The blit object orders overlapping copies within a surface itself
bool copy_2d(RivaDev* d, const Target2d& dst, uint32_t dx, uint32_t dy, const Target2d& src, uint32_t sx, uint32_t sy, uint32_t w, uint32_t h) {
    if (!usable(d, dst, dx, dy, w, h) || !usable(d, src, sx, sy, w, h) || dst.cpp != src.cpp) return false;
    dx += (dst.off & (kAlign - 1)) / dst.cpp, sx += (src.off & (kAlign - 1)) / src.cpp;
    surfaces(d, dst, src, ~0u);
    const uint32_t v[3] = {sy << 16 | sx, dy << 16 | dx, h << 16 | w};
    push(d, kScBlit, kBlitPointIn, v, 3);
    push_kick(d);
    ++d->blits;
    return true;
}

namespace {

bool hw_fill_rect(FbDev* self, uint32_t off, uint32_t pitch_px, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t rgb) {
    const uint32_t cpp = self->bpp / 8;
    return fill_2d(dev_of(self), {off, pitch_px * cpp, cpp}, x, y, w, h, rgb, ~0u);
}
bool hw_blit_2d(FbDev* self, uint32_t dst, uint32_t src, uint32_t pitch_px, uint32_t dx, uint32_t dy, uint32_t sx, uint32_t sy, uint32_t w, uint32_t h) {
    const uint32_t cpp = self->bpp / 8;
    return copy_2d(dev_of(self), {dst, pitch_px * cpp, cpp}, dx, dy, {src, pitch_px * cpp, cpp}, sx, sy, w, h);
}
bool hw_clear_z16(FbDev* self, uint32_t off, uint32_t pitch_px, uint32_t w, uint32_t h, uint16_t z) {
    return fill_2d(dev_of(self), {off, pitch_px * 2, 2}, 0, 0, w, h, z, ~0u);
}
bool hw_clear_z24s8(FbDev* self, uint32_t off, uint32_t pitch_px, uint32_t w, uint32_t h, uint32_t value, uint32_t which) {
    const uint32_t mask = (which & 1u ? 0x00ffffffu : 0u) | (which & 2u ? 0xff000000u : 0u);
    return fill_2d(dev_of(self), {off, pitch_px * 4, 4}, 0, 0, w, h, value, mask);
}
bool hw_fill_area(FbDev* self, const Area& a, uint32_t w, uint32_t h, uint32_t bytes, uint32_t pixel) {
    if (a.off > UINT32_MAX) return false;
    return fill_2d(dev_of(self), {static_cast<uint32_t>(a.off), a.pitch, bytes}, a.x, a.y, w, h, pixel, ~0u);
}
bool hw_copy_area(FbDev* self, const Area& dst, const Area& src, uint32_t w, uint32_t h, uint32_t bytes) {
    if (dst.off > UINT32_MAX || src.off > UINT32_MAX) return false;
    const Target2d td{static_cast<uint32_t>(dst.off), dst.pitch, bytes}, ts{static_cast<uint32_t>(src.off), src.pitch, bytes};
    // the blit orders the overlap of one surface only
    const uint64_t d0 = dst.off + uint64_t{dst.y} * dst.pitch, d1 = dst.off + uint64_t{dst.y + h} * dst.pitch;
    const uint64_t s0 = src.off + uint64_t{src.y} * src.pitch, s1 = src.off + uint64_t{src.y + h} * src.pitch;
    if ((td.off != ts.off || td.pitch != ts.pitch) && d0 < s1 && s0 < d1) return false;
    return copy_2d(dev_of(self), td, dst.x, dst.y, ts, src.x, src.y, w, h);
}

} // namespace

void init_2d(FbDev& b) {
    b.hw_fill_rect = hw_fill_rect, b.hw_blit_2d = hw_blit_2d;
    b.hw_clear_z16 = hw_clear_z16, b.hw_clear_z24s8 = hw_clear_z24s8;
    b.hw_fill_area = hw_fill_area, b.hw_copy_area = hw_copy_area;
}

} // namespace fb::riva
