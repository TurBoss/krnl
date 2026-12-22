// Trident 3DImage 9750 / 9850: 2D fills and copies of the graphics engine (tridentfb's image accel, the DRM encoder)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/trident-3dimage/trident.h"

namespace fb::trident {

namespace {

constexpr uint32_t kRows = kMaxCoord + 1, kCols = kMaxCoord + 1 - 8; // a piece keeps room for the base's column offset
constexpr uint32_t kRopAnd = 0x88, kRopOr = 0xee;

uint32_t replicate(uint32_t v, uint32_t cpp) { return cpp == 1 ? (v & 0xffu) * 0x01010101u : cpp == 2 ? (v & 0xffffu) * 0x00010001u : v; }

bool usable(const TrDev* d, const Surf2d& s, uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    if (d->dead || !w || !h || (s.cpp != 1 && s.cpp != 2 && s.cpp != 4) || s.off % s.cpp || !s.pitch || s.pitch % s.cpp) return false;
    const uint32_t px = s.pitch / s.cpp;
    return !(px & 7u) && px <= kMaxPitchPx && x + w <= px && uint64_t{s.off} + uint64_t{y + h - 1} * s.pitch + uint64_t{x + w} * s.cpp <= d->base.vram_bytes;
}

// Byte address of a pixel as an 8 byte aligned base and the column within it
struct At {
    uint32_t base, x;
};
At at(const Surf2d& s, uint32_t x, uint32_t y) {
    const uint32_t a = s.off + y * s.pitch + x * s.cpp;
    return {a & ~7u, (a & 7u) / s.cpp};
}

// Surface registers of every 2D operation; the clip window goes back to the whole range the 3D state narrowed
void surface(TrDev* d, uint32_t cpp, uint32_t dst, uint32_t dst_px, uint32_t src, uint32_t src_px) {
    out(d, kCmd, kOpInit);
    out(d, kCmd, kOpDstBpp | bpp_sel(cpp));
    out(d, kCmd, kOpState);
    out(d, kColorFg, 0), out(d, kColorBg, 0), out(d, kPat0, 0), out(d, kPat1, 0);
    out(d, kCmd, kOpPitch | dst_px << 16 | src_px);
    out(d, kSrcBase, src);
    out(d, kZBase, 0);
    out(d, kDstBase, dst);
    out(d, kCmd, kOpCommit);
    out(d, kExtent, kMaxCoord << 16 | kMaxCoord);
}

void solid(TrDev* d, const Surf2d& s, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t value, uint32_t rop) {
    for (uint32_t r = 0; r < h; r += kRows)
        for (uint32_t c = 0; c < w; c += kCols) {
            const uint32_t pw = w - c < kCols ? w - c : kCols, ph = h - r < kRows ? h - r : kRows;
            const At a = at(s, x + c, y + r);
            surface(d, s.cpp, a.base, s.pitch / s.cpp, a.base, s.pitch / s.cpp);
            out(d, kCmd, kOpState);
            out(d, kCmd, kOpRop | rop);
            out(d, kColorFg, replicate(value, s.cpp));
            out(d, kDst1, a.x);
            out(d, kDst2, (ph - 1) << 16 | (a.x + pw - 1));
            out(d, kFire, kFireFill);
            ++d->fills;
        }
}

} // namespace

uint32_t bpp_sel(uint32_t cpp) { return cpp == 1 ? 0 : cpp == 2 ? 1 : 2; }

// The pixel word applies to fills too and the texture key stays on: both off after 3D (seen on a 9750)
void engine_2d(TrDev* d) {
    if (!d->state_3d) return;
    out(d, kCmd, kOpTexKey);
    out(d, kCmd, kOpPixelPlain);
    d->state_3d = false;
}

// A plane mask the engine has not is two logic operations
bool fill_2d(TrDev* d, const Surf2d& s, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t value, uint32_t mask) {
    if (!usable(d, s, x, y, w, h)) return false;
    const uint32_t all = s.cpp == 4 ? ~0u : (1u << (8 * s.cpp)) - 1u;
    mask &= all, value &= all;
    if (!mask) return true;
    engine_2d(d);
    if (mask == all) return solid(d, s, x, y, w, h, value, kRopCopy), true;
    solid(d, s, x, y, w, h, ~mask & all, kRopAnd);
    if (value & mask) solid(d, s, x, y, w, h, value & mask, kRopOr);
    return true;
}

// Copies run backwards from the last pixel where the destination follows the source in memory
bool copy_2d(TrDev* d, const Surf2d& dst, uint32_t dx, uint32_t dy, const Surf2d& src, uint32_t sx, uint32_t sy, uint32_t w, uint32_t h) {
    if (!usable(d, dst, dx, dy, w, h) || !usable(d, src, sx, sy, w, h) || dst.cpp != src.cpp) return false;
    const uint64_t d0 = dst.off + uint64_t{dy} * dst.pitch, d1 = dst.off + uint64_t{dy + h} * dst.pitch;
    const uint64_t s0 = src.off + uint64_t{sy} * src.pitch, s1 = src.off + uint64_t{sy + h} * src.pitch;
    const bool overlap = d0 < s1 && s0 < d1;
    if (overlap && dst.pitch != src.pitch) return false;
    const uint64_t da = d0 + uint64_t{dx} * dst.cpp, sa = s0 + uint64_t{sx} * src.cpp;
    const bool back = overlap && da > sa;
    engine_2d(d);
    const uint32_t nr = (h + kRows - 1) / kRows, nc = (w + kCols - 1) / kCols;
    for (uint32_t i = 0; i < nr; ++i)
        for (uint32_t j = 0; j < nc; ++j) {
            const uint32_t ri = back ? nr - 1 - i : i, cj = back ? nc - 1 - j : j;
            const uint32_t r = ri * kRows, c = cj * kCols;
            const uint32_t pw = w - c < kCols ? w - c : kCols, ph = h - r < kRows ? h - r : kRows;
            const At a = at(dst, dx + c, dy + r), b = at(src, sx + c, sy + r);
            surface(d, dst.cpp, a.base, dst.pitch / dst.cpp, b.base, src.pitch / src.cpp);
            const uint32_t s1w = b.x, s2w = (ph - 1) << 16 | (b.x + pw - 1), d1w = a.x, d2w = (ph - 1) << 16 | (a.x + pw - 1);
            out(d, kCmd, kOpState);
            out(d, kCmd, kOpRop | kRopCopy);
            out(d, kSrc1, back ? s2w : s1w);
            out(d, kSrc2, back ? s1w : s2w);
            out(d, kDst1, back ? d2w : d1w);
            out(d, kDst2, back ? d1w : d2w);
            out(d, kFire, kFireCopy | (back ? kFireReverse : 0u));
            ++d->copies;
        }
    return true;
}

namespace {

// Surfaces of the screen's pixel size, colours in its format; no 2D at 24 bits per pixel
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
bool hw_fill_area(FbDev* self, const Area& a, uint32_t w, uint32_t h, uint32_t bytes, uint32_t pixel) {
    if (a.off > UINT32_MAX) return false;
    return fill_2d(dev_of(self), {static_cast<uint32_t>(a.off), a.pitch, bytes}, a.x, a.y, w, h, pixel, ~0u);
}
bool hw_copy_area(FbDev* self, const Area& dst, const Area& src, uint32_t w, uint32_t h, uint32_t bytes) {
    if (dst.off > UINT32_MAX || src.off > UINT32_MAX) return false;
    return copy_2d(dev_of(self), {static_cast<uint32_t>(dst.off), dst.pitch, bytes}, dst.x, dst.y, {static_cast<uint32_t>(src.off), src.pitch, bytes},
                   src.x, src.y, w, h);
}

} // namespace

void init_2d(FbDev& b) {
    b.hw_fill_rect = hw_fill_rect, b.hw_blit_2d = hw_blit_2d, b.hw_clear_z16 = hw_clear_z16;
    b.hw_fill_area = hw_fill_area, b.hw_copy_area = hw_copy_area;
}

} // namespace fb::trident
