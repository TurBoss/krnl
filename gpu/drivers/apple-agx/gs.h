// Apple AGX geometry shaders on the compute path
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/pipe.h"
#include "core/shader/ir.h"
#include "core/vec.h"

namespace fb::apple_agx::gs {

// The hardware has no geometry stage (asahi lowers it to compute, agx_nir_lower_gs.c, read as documentation only).
// A draw with a geometry shader (GL 3.2 2.12) runs three steps on one buffer:
//  1. the vertex shader as the stream output variant stores the inputs of each primitive's vertices: vertex
//     (i P + p) vpp + j of P primitives per instance, nin vec4s each in the order of Layout::in;
//  2. the geometry shader as compute, thread (t, i) with t = p inv + q for invocation q, stores the vertices it emits
//     in its own region of maxv vertices of nout vec4s and their index list in a region of index_slots(): the vertex
//     slot + 1 per vertex, EndPrimitive leaves a 0 that the draw uses as restart index; the region is zeroed first;
//     the primitives it emitted go to its count word;
//  3. an indexed strip draw of all index regions with restart index 0 whose vertex shader loads the vertices.
// Strips cut by restart are those of EmitVertex/EndPrimitive, so the primitives and their order match sw_pipe's.
// Stream output adds a capture step after step 2 (lower_capture).

// Words at the start of the buffer: byte offsets and counts; capture: the first primitive of thread g is g k for
// a static k, else word g of the counts after the CPU replaced them by their prefix sums
enum Param : uint32_t {
    kPrims, kThreads, kInOff, kVtxOff, kIdxOff, kCntOff, kTotal, kWritten, kFlatFirst, kStride0,
    kParamWords = kStride0 + abi::kPipeMaxStreamBuffers + 3
};
inline constexpr uint32_t kBinding = 16;    // compute storage binding of the buffer, above the shader's own
inline constexpr uint32_t kCapBinding = 17; // capture step: stream buffer b at kCapBinding + b from its next vertex
inline constexpr uint32_t kGroup = 64;      // threads per workgroup of the compute steps
inline constexpr uint32_t kDynamic = ~0u;

struct Layout {
    uint32_t nin = 0, nout = 0;     // vec4s per input and per output vertex
    uint32_t vpp = 0, inv = 1, maxv = 0;
    gpu::shader::GsPrim out = gpu::shader::GsPrim::kPoints;
    bool adj = false;               // adjacency input
    uint32_t prims = kDynamic;      // primitives of every invocation when the code fixes them
    gpu::Vec<gpu::shader::Io> in;   // vertex stage outputs read, in buffer order
    gpu::Vec<gpu::shader::Io> outs; // the geometry shader's outputs, in vertex order
};
inline uint32_t index_slots(const Layout& l) { return (2 * l.maxv + 3) & ~3u; }
inline uint32_t out_vpp(const Layout& l) { return l.out == gpu::shader::GsPrim::kPoints ? 1 : l.out == gpu::shader::GsPrim::kLines ? 2 : 3; }

// gs: a validated geometry shader of vertex stream 0. cs: the compute step, vs: the vertex shader of the draw (storage
// binding 0 of the vertex stage is the buffer). Error text, or nullptr.
const char* lower(const gpu::shader::Module& gs, gpu::shader::Module& cs, gpu::shader::Module& vs, Layout& l);

// Primitives one invocation emits when EmitVertex and EndPrimitive run unconditionally, else kDynamic
uint32_t static_prims(const gpu::shader::Module& gs);

// Capture step, one thread per geometry thread: whole primitives of its strips (sw_pipe_geom.cc emit(), capture())
// below kWritten, primitive n at vertex n out_vpp of each stream buffer
const char* lower_capture(const Layout& l, const gpu::pipe::StreamDecl* decls, uint32_t ndecl, uint32_t nbuf,
                          gpu::shader::Module& cap);

} // namespace fb::apple_agx::gs
