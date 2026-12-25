// Antialiased lines and points for drivers whose rasterizer does not cover them as GL does: a geometry program
// expands each line segment into a quad, a fragment program variant computes the coverage of its pixel square (GL 4.6
// compatibility section 14.5.2.2) and the line stipple; another variant weights points by their circle
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/pipe.h"
#include "core/shader/ir.h"
#include <stdint.h>

namespace gpu::core::util {

// Generic varying the geometry program adds: (across, along, segment length, half width) in pixels, no perspective
inline constexpr uint8_t kLineVarying = 0xff;
// Both programs read constant buffer binding `b` (geometry: 0), two vec4s filled by line_aa_params()
inline constexpr uint32_t kLineAaVec4s = 2;

// Constants: vec4 0 = (viewport width / 2, height / 2, half line width, 0), vec4 1 = (stipple factor, pattern bits,
// 1 / factor, 0); without stipple the pattern is 0xffff with factor 1
void line_aa_params(float vp_w, float vp_h, float width, bool stipple, uint32_t factor, uint32_t pattern, uint32_t* w);

// Geometry program for lines whose vertex stage writes vs_out: each segment, clipped to w > 0, becomes a strip of
// four vertices one pixel beyond its ends and half the width plus one pixel to its sides. Varyings keep their
// perspective-correct values there; output i with flat bit i takes the provoking vertex (first or last) value.
// False for vertex outputs a geometry program cannot read (layer, viewport) or too many outputs.
bool line_aa_gs(const gpu::Vec<gpu::shader::Io>& vs_out, uint64_t flat, bool first, gpu::shader::Module& m);

// Copy of fragment module in that multiplies the alpha of its colour outputs by the coverage, with the stipple
// constants at binding *b (the first free one). Front facing reads true. False when it addresses colour outputs
// relatively or already reads kLineVarying.
bool line_aa_fs(const gpu::shader::Module& in, gpu::shader::Module& out, uint16_t* b);

// Whether a draw has smooth lines that can be such quads: not of a geometry or evaluation program, with stream output or in
// several viewports. The stipple of strips goes on across their segments, that of the quads does not.
bool line_aa_draw(const pipe::State& st, const pipe::Draw& dr);
// Bit i: output i of the vertex stage is flat for these inputs of the fragment stage
uint64_t line_aa_flat(const gpu::Vec<gpu::shader::Io>& vs_out, const gpu::Vec<gpu::shader::Io>& fs_in, uint32_t raster_flags);
// Raster state of the quads: neither culled, offset nor two-sided, the fragment program has the stipple
void line_aa_raster(pipe::Raster& rs);

// Copy of fragment module in after the code cov_code(out, ctx) emits ahead of it, which leaves a coverage in .x of the
// temp it returns (kNoRel: fails). Before each return the colour outputs' alpha is multiplied by it (scale) and pixels
// of coverage <= 0 are killed (kill); front facing reads true (front_true). False when colour outputs are addressed
// relatively.
struct CovVariant {
    bool front_true = false, scale = true, kill = false;
};
bool coverage_variant(const gpu::shader::Module& in, gpu::shader::Module& out, const CovVariant& o,
                      uint32_t (*cov_code)(gpu::shader::Module&, const void*), const void* ctx);

// Smooth points the rasterizer draws as squares of their size with PointCoord across them: the copy of fragment
// module in that multiplies the alpha of its colour outputs by clamp(size / 2 - distance from the centre, 0, 1),
// Mesa's approximation of the covered area, and discards pixels of coverage 0; the size comes from the PointCoord
// derivative. False when it addresses colour outputs relatively or with forced early tests (as poly_stipple_fs).
bool point_aa_fs(const gpu::shader::Module& in, gpu::shader::Module& out);

// Polygon stipple (GL 2.1 section 3.5.6) for drivers that draw it with the fragment program: the copy of fragment module
// in that first discards fragments whose texel of a 32 x 32 texture, repeated and nearest at FragCoord.xy / 32, reads
// x < 0.5. The texture is 2D float at the lowest sampler unit below units in does not use, returned in *unit; texel
// (x, y) is set where bit 31 - x of pattern row y is (stipple_texels). False without a free unit or with forced early
// tests (early_depth with a discard, depth or sample mask output or stores); derived early tests become late.
bool poly_stipple_fs(const gpu::shader::Module& in, gpu::shader::Module& out, uint32_t units, uint8_t* unit);
// The texels of that texture, 32 x 32 rows of one byte each, 0 or 0xff; FragCoord counts rows from the bottom in
// window space with kPipeRsFragCoordLowerLeft, so the pattern rows are not flipped
void stipple_texels(const uint32_t (&pattern)[32], uint8_t* texels);

} // namespace gpu::core::util
