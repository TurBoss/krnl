// 3dfx Voodoo Banshee, Voodoo3 and VSA-100 2D engine: solid fills and screen to screen copies
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/3dfx-voodoo/voodoo_internal.h"

namespace fb::voodoo {

namespace {

// A surface as the 2D engine addresses it: a 16 byte aligned base and the pixel offset of the rest
struct Surf2d {
    uint32_t base = 0, fmt = 0, x = 0, y = 0;
};

bool surf(const VoodooDev* d, uint64_t off, uint32_t pitch, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t cpp, Surf2d& s) {
    const uint32_t lead = static_cast<uint32_t>(off & 15u);
    if (lead % cpp || !pitch || pitch > k2dMaxStride || !w || !h) return false;
    s.base = static_cast<uint32_t>(off - lead), s.fmt = pitch | fmt_2d(cpp), s.x = x + lead / cpp, s.y = y;
    if (s.x + w > k2dMaxXY || s.y + h > k2dMaxXY || off - lead > k2dMaxAddr) return false;
    return off + uint64_t{y + h - 1u} * pitch + uint64_t{x + w} * cpp <= d->base.vram_bytes;
}

// The engine finishes earlier commands before the next one reads memory
constexpr uint32_t kNop2d[2] = {pkt2(k2dCommand), k2dCmdNop | k2dCmdGo};

} // namespace

bool vd_fill_area(FbDev* self, const Area& a, uint32_t w, uint32_t h, uint32_t bytes, uint32_t pixel) {
    VoodooDev* d = dev_of(self);
    Surf2d s;
    if (!bytes || bytes > 4 || (bytes == 4 && pixel >> 24)) return false; // open: the alpha byte of fills
    if (!surf(d, a.off, a.pitch, a.x, a.y, w, h, bytes, s) || !ring_begin(d, Engine::k2d, 2 + 9)) return false;
    const uint32_t c[11] = {kNop2d[0], kNop2d[1],
                            pkt2(k2dClip0Min | k2dClip0Max | k2dDstBase | k2dDstFormat | k2dColorFore | k2dDstSize | k2dDstXY | k2dCommand),
                            s.y << 16 | s.x, (s.y + h) << 16 | (s.x + w), s.base, s.fmt, pixel, h << 16 | w, s.y << 16 | s.x,
                            k2dCmdFill | k2dCmdGo | k2dRopCopy << k2dRopShift};
    ring_write(d, c, 11);
    d->tex_dirty = true;
    return true;
}

// Rows of w x h pixels; flip_y: the first source row goes to the last destination row
bool copy_2d(VoodooDev* d, uint64_t dst, uint32_t dpitch, uint32_t dx, uint32_t dy, uint64_t src, uint32_t spitch, uint32_t sx, uint32_t sy,
             uint32_t w, uint32_t h, uint32_t cpp, bool flip_y) {
    Surf2d ds, ss;
    if (!surf(d, dst, dpitch, dx, dy, w, h, cpp, ds) || !surf(d, src, spitch, sx, sy, w, h, cpp, ss)) return false;
    const bool same = ds.base == ss.base && ds.fmt == ss.fmt;
    const uint64_t d0 = dst + uint64_t{dy} * dpitch, d1 = dst + uint64_t{dy + h} * dpitch, s0 = src + uint64_t{sy} * spitch, s1 = src + uint64_t{sy + h} * spitch;
    const bool overlap = d0 < s1 && s0 < d1;
    if ((overlap && !same) || (flip_y && overlap)) return false;
    // the X driver waits for the engine before and after copies inside one surface
    if (same && overlap && !ring_kick(d)) return false;
    uint32_t cmd = k2dCmdBlt | k2dCmdGo | k2dRopCopy << k2dRopShift;
    uint32_t ax = ss.x, ay = ss.y, bx = ds.x, by = ds.y;
    if (same && overlap) {
        if (ay < by) cmd |= k2dCmdYbt;
        else if (ay == by && ax < bx) cmd |= k2dCmdXrl;
    }
    if (cmd & k2dCmdYbt) ay += h - 1u, by += h - 1u;
    if (cmd & k2dCmdXrl) ax += w - 1u, bx += w - 1u;
    const uint32_t runs = flip_y ? h : 1u, rows = flip_y ? 1u : h;
    for (uint32_t r = 0; r < runs; ++r) {
        if (!ring_begin(d, Engine::k2d, 2 + 11)) return false;
        const uint32_t ty = flip_y ? by + h - 1u - r : by, fy = flip_y ? ay + r : ay;
        const uint32_t c[13] = {kNop2d[0], kNop2d[1],
                                pkt2(k2dClip0Min | k2dClip0Max | k2dDstBase | k2dDstFormat | k2dSrcBase | k2dSrcFormat | k2dSrcXY | k2dDstSize | k2dDstXY | k2dCommand),
                                ds.y << 16 | ds.x, (ds.y + h) << 16 | (ds.x + w), ds.base, ds.fmt, ss.base, ss.fmt, fy << 16 | ax, rows << 16 | w, ty << 16 | bx, cmd};
        ring_write(d, c, 13);
    }
    d->tex_dirty = true;
    return !(same && overlap) || ring_kick(d);
}

bool vd_copy_area(FbDev* self, const Area& a, const Area& b, uint32_t w, uint32_t h, uint32_t bytes) {
    if (!bytes || bytes > 4) return false;
    return copy_2d(dev_of(self), a.off, a.pitch, a.x, a.y, b.off, b.pitch, b.x, b.y, w, h, bytes, false);
}

// Surfaces of the screen's pixel size, packed 24 bpp included
bool vd_fill_rect(FbDev* self, uint32_t dst, uint32_t pitch_px, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t px) {
    const uint32_t cpp = self->bpp / 8u;
    return vd_fill_area(self, {dst, pitch_px * cpp, x, y}, w, h, cpp, cpp == 4 ? px & 0xffffffu : px);
}

bool vd_blit_2d(FbDev* self, uint32_t dst, uint32_t src, uint32_t pitch_px, uint32_t dx, uint32_t dy, uint32_t sx, uint32_t sy, uint32_t w, uint32_t h) {
    const uint32_t cpp = self->bpp / 8u;
    return copy_2d(dev_of(self), dst, pitch_px * cpp, dx, dy, src, pitch_px * cpp, sx, sy, w, h, cpp, false);
}

} // namespace fb::voodoo
