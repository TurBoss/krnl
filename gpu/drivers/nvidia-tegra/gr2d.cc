// NVIDIA Tegra20/30 2D engine command words
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/nvidia-tegra/gr2d.h"

namespace fb::tegra {

namespace {

constexpr uint32_t kMaxDim = 0xFFFFu; // 16-bit size and position fields

bool rect_in(const Surface& s, uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    return w && h && w <= kMaxDim && h <= kMaxDim && x <= s.width && w <= s.width - x && y <= s.height &&
           h <= s.height - y;
}

void prologue(Stream& s, uint32_t control, uint32_t tilemode) {
    s.push(op::mask(gr2d::kTrigger, 1u << 0 | 1u << (gr2d::kCmdsel - gr2d::kTrigger)));
    s.push(gr2d::kDstPos);
    s.push(0);
    s.push(op::mask(gr2d::kControlSecond, 7));
    s.push(0);
    s.push(control);
    s.push(gr2d::kRopCopy);
    s.push(op::nonincr(gr2d::kTileMode, 1));
    s.push(tilemode);
}

uint32_t bit(uint32_t reg, uint32_t base) { return 1u << (reg - base); }

} // namespace

bool surface_valid(const Surface& s) {
    if (!s.iova || !s.width || !s.height || (s.cpp != 1 && s.cpp != 2 && s.cpp != 4)) return false;
    if (s.pitch < s.width * s.cpp) return false;
    return !s.tiled || s.pitch % 256u == 0;
}

bool gr2d_fill(Stream& s, const Surface& dst, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t color) {
    if (!surface_valid(dst) || !rect_in(dst, x, y, w, h) || s.room() < 17u) return false;
    prologue(s, gr2d::depth(dst.cpp) | gr2d::kSrcSolid | gr2d::kTurboFill, dst.tiled ? gr2d::kDstTiled : 0u);
    s.push(op::mask(gr2d::kDstBase, bit(gr2d::kDstBase, gr2d::kDstBase) | bit(gr2d::kDstStride, gr2d::kDstBase)));
    s.push(dst.iova);
    s.push(dst.pitch);
    s.push(op::nonincr(gr2d::kSrcFgColor, 1));
    s.push(color);
    s.push(op::mask(gr2d::kDstSize, bit(gr2d::kDstSize, gr2d::kDstSize) | bit(gr2d::kDstPos, gr2d::kDstSize)));
    s.push(h << 16 | w);
    s.push(y << 16 | x);
    return !s.overflow;
}

bool gr2d_copy(Stream& s, const Surface& dst, uint32_t dx, uint32_t dy, const Surface& src, uint32_t sx, uint32_t sy,
               uint32_t w, uint32_t h) {
    if (!surface_valid(dst) || !surface_valid(src) || dst.cpp != src.cpp || !rect_in(dst, dx, dy, w, h) ||
        !rect_in(src, sx, sy, w, h) || s.room() < 17u)
        return false;
    uint32_t control = gr2d::kSrcSameDepth | gr2d::depth(dst.cpp);
    const bool same = dst.iova == src.iova;
    if (same && (src.pitch != dst.pitch || src.tiled != dst.tiled)) return false;
    // Overlap: start at the far end when the destination lies behind the source
    if (same && sx < dx + w && dx < sx + w && sy < dy + h && dy < sy + h) {
        if (dx > sx) control |= gr2d::kXDir, sx += w - 1u, dx += w - 1u;
        if (dy > sy) control |= gr2d::kYDir, sy += h - 1u, dy += h - 1u;
    }
    prologue(s, control, (dst.tiled ? gr2d::kDstTiled : 0u) | (src.tiled ? gr2d::kSrcTiled : 0u));
    const uint32_t regs[] = {gr2d::kDstBase, gr2d::kDstStride, gr2d::kSrcBase, gr2d::kSrcStride,
                             gr2d::kDstSize, gr2d::kSrcPos,    gr2d::kDstPos};
    uint32_t mask = 0;
    for (uint32_t r : regs) mask |= bit(r, gr2d::kDstBase);
    s.push(op::mask(gr2d::kDstBase, mask));
    s.push(dst.iova);
    s.push(dst.pitch);
    s.push(src.iova);
    s.push(src.pitch);
    s.push(h << 16 | w);
    s.push(sy << 16 | sx);
    s.push(dy << 16 | dx);
    return !s.overflow;
}

} // namespace fb::tegra
