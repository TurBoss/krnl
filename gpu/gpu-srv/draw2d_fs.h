// Built-in shaders of the gpu-srv 2D commands
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/shader/ir.h"

namespace gpusrv::draw2d {

// Vertex attributes (vec4 unless noted), passed on as varyings with the same index:
//   kPos:  0 = clip x, y
//   kRect: 0 = clip x, y, source position; 1 = first and last source pixel centre (x0, y0, x1, y1);
//          2 = mask position, source x step, mask x step; 3 = mask pixel centres
//   kText: 0 = clip x, y, atlas position; 1 = foreground, 2 = background (straight RGBA8)
// Positions are in pixels of the sampled surface.
enum class Layout : uint8_t { kPos, kRect, kText };
constexpr uint32_t attr_count(Layout l) { return l == Layout::kPos ? 1 : l == Layout::kText ? 3 : 4; }
constexpr uint32_t vertex_bytes(Layout l) { return l == Layout::kPos ? 16 : l == Layout::kText ? 24 : 64; }

enum class Source : uint8_t { kSolid, kTex, kBytes24, kText };  // unit 0; kBytes24: packed pixels in an R8 texture
enum class Cover : uint8_t { kNone, kTex, kBits };           // unit 1; kBits: 1 bpp rows in an R8 texture
enum class Out : uint8_t { kRgba, kBgra, kAlpha, kBytes24 }; // kBytes24: R8 target three times as wide

// Fragment program. Constants: c0 = colour, c1 = 1 / source size, straight alpha flag, c2 = 1 / mask size.
struct Variant {
    Source src = Source::kSolid;
    Cover cover = Cover::kNone;
    Out out = Out::kRgba;
    bool linear = false;                   // kBytes24 filters in the program
    bool src_bgr = false, dst_bgr = false; // byte order of kBytes24: red first
    uint32_t key() const {
        return static_cast<uint32_t>(src) | static_cast<uint32_t>(cover) << 2 | static_cast<uint32_t>(out) << 4 |
               uint32_t{linear} << 6 | uint32_t{src_bgr} << 7 | uint32_t{dst_bgr} << 8;
    }
};

bool build_vs(Layout l, gpu::shader::Module& m);
bool build_fs(const Variant& v, gpu::shader::Module& m);

} // namespace gpusrv::draw2d
