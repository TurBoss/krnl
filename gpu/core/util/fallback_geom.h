// Draw fallback on the CPU: vertex program, clipping, culling, polygon modes, offset, line stipple, smooth lines
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/pipe.h"
#include "core/shader/interp.h"
#include "core/util/prim_convert.h"

// The stages of Mesa's draw module that grate_draw_fallback.c uses, with its order: clip, flat shading, cull, two-sided
// colour, offset, polygon mode, stipple. The vertices come out in clip space again, with the window space changes
// (offset, stipple, quads) taken back through the viewport, for a pass-through vertex program on the hardware.
namespace fb::fallback {

using prim::line_prim;
using prim::outlines;
using prim::tri_prim;

enum class Kind : uint8_t { kTriangles, kLines, kPoints, kAaQuads };

// Vertices of one primitive type, in the order of the draw
struct Run {
    Kind kind;
    uint32_t first, count;
    bool back = false; // outlines or vertices of back faces (unfilled polygon modes): the back's stencil state applies
};

struct Params {
    const uint8_t* (*mem)(const gpu::pipe::Mem& m);                 // CPU view of device memory, null if none
    const uint8_t* (*cbuf)(const gpu::pipe::CBuf& c, uint32_t& bytes); // CPU view of a constant buffer
    float zres = 0.0f;       // window depth of one polygon offset unit
    float line_nudge = 0.0f; // lines running down their major axis move up it by this much (the rasterizer's line ends)
    uint32_t subpixels = 0;  // the rasterizer's vertex grid per pixel: stipple dashes are cut where the line crosses it
    bool clamps_depth = false; // the rasterizer clamps fragment depth as GL 4.6 14.6.5 and 17.3.4: offset unclamped
    bool coverage = false;   // vertices end with the coverage geometry of smooth lines (aaline_quad)
};

struct Output {
    gpu::Vec<uint32_t> outputs; // vertex stage outputs the vertices carry after the position, 4 words each
    uint32_t stride = 0;        // words of a vertex: clip position, outputs, the coverage geometry with Params::coverage
    gpu::Vec<uint32_t> words;
    gpu::Vec<Run> runs;
};

// The vertex stage outputs a vertex carries: all but position and clip and cull distances
bool carried(const gpu::shader::Module& vs, gpu::Vec<uint32_t>& out);

// Runs vs (the program of st.vs_ir) over the vertices of d and the primitives through the stages; false on failure
bool run(const gpu::pipe::State& st, const gpu::pipe::Draw& d, const gpu::shader::interp::Program* vs, const Params& p,
         Output& out);

} // namespace fb::fallback
