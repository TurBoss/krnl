// Silicon Motion Lynx3D family: fills and copies of the drawing engine (xf86-video-siliconmotion smi_exa.c)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Base addresses in 8 byte units, coordinates and pitches in pixels; at 24 bpp in bytes, as the X driver programs it.

#include "drivers/smi-lynx3d/lynx3d.h"

namespace fb::lynx3d {

namespace {

struct Setup {
    uint32_t base = 0, fmt = 0, pitch = 0, x = 0, unit = 1; // x: first pixel or byte past the base; unit: bytes of one
};

// The engine's view of a surface, false where its fields cannot hold it
bool setup(const LxDev* d, const Surf2d& s, uint32_t x, uint32_t y, uint32_t w, uint32_t h, Setup& o) {
    if (!w || !h || s.cpp < 1 || s.cpp > 4 || s.pitch % (s.cpp == 3 ? 1u : s.cpp) || w * s.cpp > s.pitch) return false;
    if (s.off + uint64_t{y + h - 1u} * s.pitch + uint64_t{x + w} * s.cpp > d->base.vram_bytes) return false;
    const uint32_t extra = static_cast<uint32_t>(s.off & 7u);
    o.unit = s.cpp == 3 ? 1u : s.cpp;
    if (extra % o.unit) return false;
    o.base = static_cast<uint32_t>(s.off >> 3);
    o.fmt = (s.cpp == 1 ? kFmt8 : s.cpp == 2 ? kFmt16 : s.cpp == 3 ? kFmt24 : kFmt32);
    o.pitch = s.pitch / o.unit;
    o.x = extra / o.unit + x * (s.cpp == 3 ? 3u : 1u);
    const uint32_t wu = w * (s.cpp == 3 ? 3u : 1u);
    return o.pitch <= kMax2d && o.x + wu <= kMax2d && y + h <= kMax2d;
}

bool begin_2d(LxDev* d) {
    if (d->dead || (d->busy_3d && !wait_3d(d))) return false;
    d->busy_3d = false;
    return wait_fifo(d);
}

} // namespace

bool fill_2d(LxDev* d, const Surf2d& s, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t value, uint32_t mask) {
    Setup o;
    if (!setup(d, s, x, y, w, h, o) || (s.cpp != 2 && (mask & 0xffff) != 0xffff) || !begin_2d(d)) return false;
    const uintptr_t r = d->regs;
    const uint32_t wu = w * (s.cpp == 3 ? 3u : 1u);
    w32(r, kDprWidth, o.pitch << 16 | o.pitch), w32(r, kDprPitch, o.pitch << 16 | o.pitch);
    w32(r, kDprPlane, s.cpp == 2 ? (mask & 0xffffu) | 0xffff0000u : ~0u);
    w32(r, kDprFmt, o.fmt), w32(r, kDprSrcBase, o.base), w32(r, kDprDstBase, o.base);
    w32(r, kDprFg, s.cpp == 1 ? value & 0xffu : s.cpp == 2 ? value & 0xffffu : s.cpp == 3 ? value & 0xffffffu : value);
    w32(r, kDprPatLo, ~0u), w32(r, kDprPatHi, ~0u);
    w32(r, kDprCmd, kRopPat | kCmdQuick);
    w32(r, kDprDst, o.x << 16 | y), w32(r, kDprDim, wu << 16 | h);
    d->busy_2d = true, ++d->fills;
    return true;
}

// Like memmove for one pitch; from the bottom right corner where the destination follows the source
bool copy_2d(LxDev* d, const Surf2d& dst, uint32_t dx, uint32_t dy, const Surf2d& src, uint32_t sx, uint32_t sy, uint32_t w, uint32_t h) {
    Setup od, os;
    if (dst.cpp != src.cpp || !setup(d, dst, dx, dy, w, h, od) || !setup(d, src, sx, sy, w, h, os)) return false;
    const uint64_t da = dst.off + uint64_t{dy} * dst.pitch + dx * dst.cpp, sa = src.off + uint64_t{sy} * src.pitch + sx * src.cpp;
    const uint64_t dend = da + uint64_t{h - 1u} * dst.pitch + w * dst.cpp, send = sa + uint64_t{h - 1u} * src.pitch + w * src.cpp;
    const bool overlap = da < send && sa < dend;
    if (overlap && dst.pitch != src.pitch) return false;
    const bool rtl = overlap && da > sa;
    if (!begin_2d(d)) return false;
    const uintptr_t r = d->regs;
    const uint32_t k = dst.cpp == 3 ? 3u : 1u, wu = w * k;
    uint32_t x0 = os.x, y0 = sy, x1 = od.x, y1 = dy;
    if (rtl) x0 += wu - 1u, x1 += wu - 1u, y0 += h - 1u, y1 += h - 1u;
    w32(r, kDprWidth, od.pitch << 16 | os.pitch), w32(r, kDprPitch, od.pitch << 16 | os.pitch);
    w32(r, kDprPlane, ~0u), w32(r, kDprFmt, od.fmt), w32(r, kDprSrcBase, os.base), w32(r, kDprDstBase, od.base);
    w32(r, kDprCmd, kRopCopy | kCmdQuick | (rtl ? kCmdRtl : 0u));
    w32(r, kDprSrc, x0 << 16 | y0), w32(r, kDprDst, x1 << 16 | y1), w32(r, kDprDim, wu << 16 | h);
    d->busy_2d = true, ++d->copies;
    return true;
}

namespace {

uint32_t screen_cpp(const FbDev* self) { return (self->bpp + 7) / 8; }

// 32 bpp: the bytes of one value as an 8 bpp fill, else the alpha needs the 3D engine; beyond its 4095 byte pitch the
// drawing engine leaves the alpha bytes, which scanout ignores
bool fill_any(LxDev* d, const Surf2d& s, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t v) {
    if (s.cpp != 4) return fill_2d(d, s, x, y, w, h, v);
    if (v == (v & 0xffu) * 0x01010101u) return fill_2d(d, {s.off, s.pitch, 1}, x * 4u, y, w * 4u, h, v & 0xffu);
    return fill_3d(d, s, x, y, w, h, v) || fill_2d(d, s, x, y, w, h, v);
}

bool hw_fill_rect(FbDev* self, uint32_t off, uint32_t pitch_px, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t rgb) {
    return fill_any(dev_of(self), {off, pitch_px * screen_cpp(self), screen_cpp(self)}, x, y, w, h, rgb);
}
bool hw_blit_2d(FbDev* self, uint32_t dst, uint32_t src, uint32_t pitch_px, uint32_t dx, uint32_t dy, uint32_t sx, uint32_t sy, uint32_t w, uint32_t h) {
    const uint32_t cpp = screen_cpp(self);
    return copy_2d(dev_of(self), {dst, pitch_px * cpp, cpp}, dx, dy, {src, pitch_px * cpp, cpp}, sx, sy, w, h);
}
bool hw_clear_z16(FbDev* self, uint32_t off, uint32_t pitch_px, uint32_t w, uint32_t h, uint16_t z) {
    return fill_2d(dev_of(self), {off, pitch_px * 2, 2}, 0, 0, w, h, z);
}
bool hw_fill_area(FbDev* self, const Area& a, uint32_t w, uint32_t h, uint32_t bytes, uint32_t pixel) {
    return fill_any(dev_of(self), {a.off, a.pitch, bytes}, a.x, a.y, w, h, pixel);
}
bool hw_copy_area(FbDev* self, const Area& dst, const Area& src, uint32_t w, uint32_t h, uint32_t bytes) {
    return copy_2d(dev_of(self), {dst.off, dst.pitch, bytes}, dst.x, dst.y, {src.off, src.pitch, bytes}, src.x, src.y, w, h);
}

} // namespace

void init_2d(FbDev& b) {
    b.hw_fill_rect = hw_fill_rect, b.hw_blit_2d = hw_blit_2d, b.hw_clear_z16 = hw_clear_z16;
    b.hw_fill_area = hw_fill_area, b.hw_copy_area = hw_copy_area;
}

} // namespace fb::lynx3d
