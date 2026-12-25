// VMware SVGA3D: geometry shaders of the driver for primitives D3D10 rasterizes differently from GL
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/vmware-svga/sm4.h"

namespace fb::svga {

// Triangles in polygon mode line or point: their boundary edges or vertices
enum : uint8_t { kExpandNone, kExpandPoints, kExpandLines, kExpandTriLines, kExpandTriPoints, kExpandLineCount, kExpandScan };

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
// Stippled strips and loops are drawn as line lists whose word is the segment's number in its strip: kExpandLineCount
// writes each segment's stipple advance (fragments, or the length of antialiased lines) by stream output, then passes
// of kExpandScan (a VS) sum kExpandScanRadix values of the previous pass (unit 1) at steps of row + 6 y, which leaves
// the inclusive sums per strip; the strip GS (key strip) starts at the sum before its segment. Row + 6: segments per
// instance, step, -, -. Instances come first in the order of stream output (kSm4InstVar from the VS).
constexpr uint32_t kExpandRows = 7, kExpandScanRadix = 4;
struct ExpandKey {
    uint8_t kind = kExpandNone;
    bool prog_size = false;    // points: the size from the VS
    bool sprite = false;       // the FS reads kPointCoord
    bool sprite_lower = false; // its t counted from the bottom
    bool grid = false;         // points without sprite rules: integer width centred on GL's pixel grid
    bool win_lower = false;    // GL's window y runs against the target rows
    bool prim_id = false;      // the FS reads kPrimitiveId
    bool first = false;        // lines: flat values of the first vertex
    bool stipple = false;      // lines: the stipple start for the FS
    bool offset = false;       // triangles: polygon offset
    bool aa = false;           // antialiased lines or points: the frame of the FS's coverage (kSm4AaVar)
    bool strip = false;        // lines: the stipple counter of their strip from the scan
    uint64_t flat = 0, nopersp = 0; // VS output registers the FS reads flat or without perspective
    gpu::Vec<ExpandIn> vin;         // the VS outputs by register
    bool same(const ExpandKey& o) const;
    bool copy(const ExpandKey& o);
};

// The shader of a key in the IR (kExpandScan a VS, the others GS); nullptr or what failed
const char* expand_gs(const ExpandKey& k, gpu::shader::Module& m);

} // namespace fb::svga
