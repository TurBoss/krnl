// 3dfx Voodoo Banshee, Voodoo3 and VSA-100 2D engine: solid fills and screen to screen copies, linear and in tiles
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/3dfx-voodoo/voodoo_internal.h"

namespace fb::voodoo {

namespace {

// A surface as the 2D engine addresses it: a 16 byte aligned base and the pixel offset of the rest; in tiles a page
struct Surf2d {
    uint32_t base = 0, fmt = 0, x = 0, y = 0;
    uint64_t lo = 0, hi = 0; // the memory of the rows
};

bool surf(const VoodooDev* d, const Plane& p, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t cpp, Surf2d& s) {
    if (!p.pitch || !w || !h) return false;
    if (p.tiled) {
        const uint32_t tiles = p.pitch / kTileX;
        if ((p.off & (kTilePage - 1u)) || p.pitch % kTileX || tiles > kMaxTileStride || (x + w) * cpp > p.pitch || x + w > k2dMaxXY ||
            y + h > k2dMaxXY || p.off > k2dMaxAddr)
            return false;
        s.base = static_cast<uint32_t>(p.off) | k2dBaseTiled, s.fmt = tiles | fmt_2d(cpp), s.x = x, s.y = y;
        s.lo = p.off + tile_bytes(tiles, y + 1u) - uint64_t{tiles} * kTilePage, s.hi = p.off + tile_bytes(tiles, y + h);
        return s.hi <= d->base.vram_bytes;
    }
    const uint32_t lead = static_cast<uint32_t>(p.off & 15u);
    if (lead % cpp || p.pitch > k2dMaxStride) return false;
    s.base = static_cast<uint32_t>(p.off - lead), s.fmt = p.pitch | fmt_2d(cpp), s.x = x + lead / cpp, s.y = y;
    if (s.x + w > k2dMaxXY || s.y + h > k2dMaxXY || p.off - lead > k2dMaxAddr) return false;
    s.lo = p.off + uint64_t{y} * p.pitch, s.hi = p.off + uint64_t{y + h - 1u} * p.pitch + uint64_t{x + w} * cpp;
    return s.hi <= d->base.vram_bytes;
}

// The engine finishes earlier commands before the next one reads memory
constexpr uint32_t kNop2d[2] = {pkt2(k2dCommand), k2dCmdNop | k2dCmdGo};

} // namespace

bool fill_2d(VoodooDev* d, const Plane& p, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t cpp, uint32_t pixel) {
    Surf2d s;
    if (!cpp || cpp > 4 || (cpp == 4 && pixel >> 24)) return false; // open: the alpha byte of fills
    if (!surf(d, p, x, y, w, h, cpp, s) || !ring_begin(d, Engine::k2d, 2 + 9)) return false;
    const uint32_t c[11] = {kNop2d[0], kNop2d[1],
                            pkt2(k2dClip0Min | k2dClip0Max | k2dDstBase | k2dDstFormat | k2dColorFore | k2dDstSize | k2dDstXY | k2dCommand),
                            s.y << 16 | s.x, (s.y + h) << 16 | (s.x + w), s.base, s.fmt, pixel, h << 16 | w, s.y << 16 | s.x,
                            k2dCmdFill | k2dCmdGo | k2dRopCopy << k2dRopShift};
    ring_write(d, c, 11);
    d->tex_dirty = true;
    return true;
}

bool vd_fill_area(FbDev* self, const Area& a, uint32_t w, uint32_t h, uint32_t bytes, uint32_t pixel) {
    return fill_2d(dev_of(self), {a.off, a.pitch, false}, a.x, a.y, w, h, bytes, pixel);
}

// Rows of w x h pixels; flip_y: the first source row goes to the last destination row
bool copy_2d(VoodooDev* d, const Plane& dst, uint32_t dx, uint32_t dy, const Plane& src, uint32_t sx, uint32_t sy, uint32_t w, uint32_t h,
             uint32_t cpp, bool flip_y) {
    Surf2d ds, ss;
    if (!surf(d, dst, dx, dy, w, h, cpp, ds) || !surf(d, src, sx, sy, w, h, cpp, ss)) return false;
    const bool same = ds.base == ss.base && ds.fmt == ss.fmt;
    const bool overlap = ds.lo < ss.hi && ss.lo < ds.hi;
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
    return copy_2d(dev_of(self), {a.off, a.pitch, false}, a.x, a.y, {b.off, b.pitch, false}, b.x, b.y, w, h, bytes, false);
}

// Surfaces of the screen's pixel size, packed 24 bpp included
bool vd_fill_rect(FbDev* self, uint32_t dst, uint32_t pitch_px, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t px) {
    const uint32_t cpp = self->bpp / 8u;
    return vd_fill_area(self, {dst, pitch_px * cpp, x, y}, w, h, cpp, cpp == 4 ? px & 0xffffffu : px);
}

bool vd_blit_2d(FbDev* self, uint32_t dst, uint32_t src, uint32_t pitch_px, uint32_t dx, uint32_t dy, uint32_t sx, uint32_t sy, uint32_t w, uint32_t h) {
    const uint32_t cpp = self->bpp / 8u;
    return copy_2d(dev_of(self), {dst, pitch_px * cpp, false}, dx, dy, {src, pitch_px * cpp, false}, sx, sy, w, h, cpp, false);
}

// Fills and copies of gpu-srv on colour buffers, of which one may be in tiles; 1 bpp text goes through the pipe
bool vd_color_2d(FbDev* self, const ColorOp& op) {
    const ColorSurf& c = *op.dst;
    auto plane = [](const ColorSurf& s) { return Plane{s.vram_off, s.pitch, s.tiling != 0}; };
    if ((c.tiling && c.tiling != kTiling) || op.bytes == 3) return false;
    switch (op.kind) {
    case ColorOpKind::kFill: return fill_2d(dev_of(self), plane(c), op.x, op.y, op.w, op.h, op.bytes, op.pixel);
    case ColorOpKind::kCopy:
        if (!op.src || (op.src->tiling && op.src->tiling != kTiling)) return false;
        return copy_2d(dev_of(self), plane(c), op.x, op.y, plane(*op.src), op.sx, op.sy, op.w, op.h, op.bytes, false);
    case ColorOpKind::kMono: return false;
    }
    return false;
}

} // namespace fb::voodoo
