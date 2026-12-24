// Software 2D fills, copies, composition and text for devices without a programmable pipe
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/fmt2d.h"
#include <stddef.h>

// Semantics of kComposite and kText in abi/drm.h. Callers validate and clip: every rectangle lies inside its
// surfaces, and source and mask do not overlap the destination unless stated.
namespace gpu::sw2d {

struct Surf {
    volatile uint8_t* p = nullptr;
    uint32_t w = 0, h = 0, pitch = 0; // pitch is a multiple of the pixel size
    abi::Fmt2d fmt = abi::Fmt2d::kNative;
};

// One sampled axis of a clipped rectangle: position of the first destination pixel centre, step per destination
// pixel and the source pixels [lo, hi) it may read.
struct Axis {
    double u0 = 0.5, du = 1.0;
    int32_t lo = 0, hi = 1;
};

struct Quad {
    uint32_t x = 0, y = 0, w = 0, h = 0; // destination after clipping, not empty
    Axis s[2], m[2];                     // source and mask, x and y
};

// Unscaled and unmirrored with every position inside the source: (sx, sy) is the pixel under the first destination pixel.
bool inside(const Quad& q, uint32_t& sx, uint32_t& sy);

struct Paint {
    abi::CompOp op = abi::CompOp::kSrc;
    uint32_t flags = 0;          // kComp*
    uint32_t color = 0xffffffff; // solid colour, or modulation of the source
    bool has_src = false, has_mask = false;
};

// Destination pixels [x0, x1) x [y0, y1)
struct Box {
    uint32_t x0 = 0, y0 = 0, x1 = 0, y1 = 0;
};

struct Glyph {
    uint32_t x = 0, y = 0, w = 0, h = 0; // destination after clipping
    uint32_t ax = 0, ay = 0;             // atlas pixel of the first destination pixel
    uint32_t fg = 0, bg = 0;             // straight ARGB
    bool blank = false;                  // background only
};

// Positions closer than this below a pixel boundary round up (absorbs the step rounding of scaled rectangles).
constexpr double kNearestBias = 1.0 / 1024;

void fill(const Surf& d, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t pixel);
// Bit copy between surfaces of equal pixel size with memmove semantics.
void copy(const Surf& d, uint32_t dx, uint32_t dy, const Surf& s, uint32_t sx, uint32_t sy, uint32_t w, uint32_t h);
// clip: only destination pixels in it are written, sampled at the positions of the whole rectangles
bool composite(const Surf& d, const Paint& p, const Surf& src, const Surf& mask, const Quad* q, size_t n, const Box* clip = nullptr);
void text(const Surf& d, const Surf& atlas, bool background, const Glyph* g, size_t n, const Box* clip = nullptr);

// One pixel as 0xAARRGGBB, components rounded to 8 bits, alpha 0xff for formats without it.
uint32_t read_argb(const Surf& s, uint32_t x, uint32_t y);

} // namespace gpu::sw2d
