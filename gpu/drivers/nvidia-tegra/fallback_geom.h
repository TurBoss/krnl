// Draw fallback on the CPU: vertex program, clipping, culling, polygon modes, offset, line stipple, smooth lines
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/pipe.h"
#include "core/shader/interp.h"

// The stages of Mesa's draw module that grate_draw_fallback.c uses, with its order: clip, flat shading, cull, two-sided
// colour, offset, polygon mode, stipple. The vertices come out in clip space again, with the window space changes
// (offset, stipple, quads) taken back through the viewport, for a pass-through vertex program on the hardware.
namespace fb::tegra::fallback {

inline bool tri_prim(abi::PipePrim p) {
    using abi::PipePrim;
    return p == PipePrim::kTriangles || p == PipePrim::kTriangleStrip || p == PipePrim::kTriangleFan ||
           p == PipePrim::kQuads || p == PipePrim::kQuadStrip || p == PipePrim::kPolygon;
}
inline bool line_prim(abi::PipePrim p) {
    return p == abi::PipePrim::kLines || p == abi::PipePrim::kLineLoop || p == abi::PipePrim::kLineStrip;
}

// Primitives of a segment as outlines (vertex positions in the draw) with the position of the provoking vertex;
// the outline keeps the orientation of the primitive (GL 2.1 2.6.1, ARB_provoking_vertex table 2.11a)
template <class F> void outlines(abi::PipePrim p, uint32_t s0, uint32_t n, bool last, F&& f) {
    using abi::PipePrim;
    uint32_t o[4];
    switch (p) {
    case PipePrim::kPoints:
        for (uint32_t i = 0; i < n; ++i) o[0] = s0 + i, f(o, 1u, 0u);
        break;
    case PipePrim::kLines:
        for (uint32_t i = 0; i + 1u < n; i += 2) o[0] = s0 + i, o[1] = s0 + i + 1u, f(o, 2u, last ? 1u : 0u);
        break;
    case PipePrim::kLineStrip: case PipePrim::kLineLoop:
        for (uint32_t i = 0; i + 1u < n; ++i) o[0] = s0 + i, o[1] = s0 + i + 1u, f(o, 2u, last ? 1u : 0u);
        if (p == PipePrim::kLineLoop && n > 2) o[0] = s0 + n - 1u, o[1] = s0, f(o, 2u, last ? 1u : 0u);
        break;
    case PipePrim::kTriangles:
        for (uint32_t i = 0; i + 2u < n; i += 3) o[0] = s0 + i, o[1] = s0 + i + 1u, o[2] = s0 + i + 2u, f(o, 3u, last ? 2u : 0u);
        break;
    case PipePrim::kTriangleStrip:
        for (uint32_t i = 0; i + 2u < n; ++i) {
            const bool odd = i & 1u;
            o[0] = s0 + i + (odd ? 1u : 0u), o[1] = s0 + i + (odd ? 0u : 1u), o[2] = s0 + i + 2u;
            f(o, 3u, last ? 2u : odd ? 1u : 0u);
        }
        break;
    case PipePrim::kTriangleFan:
        for (uint32_t i = 1; i + 1u < n; ++i) o[0] = s0, o[1] = s0 + i, o[2] = s0 + i + 1u, f(o, 3u, last ? 2u : 1u);
        break;
    case PipePrim::kQuads:
        for (uint32_t i = 0; i + 3u < n; i += 4)
            o[0] = s0 + i, o[1] = s0 + i + 1u, o[2] = s0 + i + 2u, o[3] = s0 + i + 3u, f(o, 4u, last ? 3u : 0u);
        break;
    case PipePrim::kQuadStrip:
        for (uint32_t i = 0; i + 3u < n; i += 2)
            o[0] = s0 + i, o[1] = s0 + i + 1u, o[2] = s0 + i + 3u, o[3] = s0 + i + 2u, f(o, 4u, last ? 2u : 0u);
        break;
    default: break;
    }
}

enum class Kind : uint8_t { kTriangles, kLines, kPoints, kAaQuads };

// Vertices of one primitive type, in the order of the draw
struct Run {
    Kind kind;
    uint32_t first, count;
};

struct Params {
    const uint8_t* (*mem)(const gpu::pipe::Mem& m);                 // CPU view of device memory, null if none
    const uint8_t* (*cbuf)(const gpu::pipe::CBuf& c, uint32_t& bytes); // CPU view of a constant buffer
    float zres = 0.0f;       // window depth of one polygon offset unit
    float line_nudge = 0.0f; // lines running down their major axis move up it by this much (the rasterizer's line ends)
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

} // namespace fb::tegra::fallback
