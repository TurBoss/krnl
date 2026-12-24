// VMware SVGA3D: geometry shaders of the driver for primitives D3D10 rasterizes differently from GL
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/vmware-svga/sm4.h"

namespace fb::svga {

// Triangles in polygon mode line or point: their boundary edges or vertices
enum : uint8_t { kExpandNone, kExpandPoints, kExpandLines, kExpandTriLines, kExpandTriPoints };

// A VS output register as the driver's geometry shader reads it
struct ExpandIn {
    gpu::shader::Sem sem;
    uint8_t index, mask;
};

// Driver constants of these shaders in cb15 besides the clip enables (see sm4.h): row kSm4RowGs the window transform of
// the GL viewport (cx, cy, sx, sy) in rows of the target, + 1 (2 / target width, -2 / target height, point size or half
// line width, 1 / 256 for the sub-pixel step), + 2 (depth scale sz, cz - lo, w of the near plane: 1, or 0 for half z,
// depth clamp: all bits or 0), + 3 (1 / (hi - lo) or 0, polygon offset factor, units, clamp), + 4 (r of the offset or 0
// for float depth, front sign of det(x, y, w), culled faces: bit 0 front, bit 1 back, first element of the triangle
// words), + 5 (|sz / sx|, |sz / sy|, cz, front sign of the window area). D3D's viewport covers the target with the
// depth range [lo, hi]: GL's [0, 1], or the depth range under depth clamping.
// Triangles read a word per primitive id from a buffer of uints (unit 0): bits 0-2 boundary edges from vertex 0, 1
// and 2, the GL primitive id from bit 3. Their provoking vertex is the first or the last.
constexpr uint32_t kExpandRows = 6;
struct ExpandKey {
    uint8_t kind = kExpandNone;
    bool prog_size = false;    // points: the size from the VS
    bool sprite = false;       // the FS reads kPointCoord
    bool sprite_lower = false; // its t counted from the bottom
    bool prim_id = false;      // the FS reads kPrimitiveId
    bool first = false;        // lines: flat values of the first vertex
    bool stipple = false;      // lines: the stipple start for the FS
    bool offset = false;       // triangles: polygon offset
    bool aa = false;           // antialiased lines or points: the frame of the FS's coverage (kSm4AaVar)
    uint64_t flat = 0, nopersp = 0; // VS output registers the FS reads flat or without perspective
    gpu::Vec<ExpandIn> vin;         // the VS outputs by register
    bool same(const ExpandKey& o) const;
    bool copy(const ExpandKey& o);
};

// The geometry shader of a key in the IR; nullptr or what failed
const char* expand_gs(const ExpandKey& k, gpu::shader::Module& m);

} // namespace fb::svga
