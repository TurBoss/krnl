// Software drawing of the window-space triangles of the fixed-function T&L layer (drivers/common/tnl.h): state that
// the hardware of a PipeLevel::kFixed card lacks is drawn conformantly by the software pipe
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/pipe.h"
#include "core/shader/ir.h"

namespace gpu::sw {

// Per vertex: x, y, z, 1/w (y down, z in [0, 1]), the primary colour 0xAARRGGBB and the secondary colour with the fog
// factor in its top byte as 32-bit words, then s, t, r, q of every unit below `units` (fb::tnl::Batch)
struct FixedTris {
    const float* data = nullptr;
    uint32_t stride = 0; // floats per vertex
    uint32_t verts = 0, units = 0;
    bool fill = true; // of filled polygons: the polygon stipple applies
    bool back = false; // outlines or vertices of back faces: the back's stencil state applies
    // The targets of st are the part of the window from (x0, y0) on, which has `height` rows
    int32_t x0 = 0, y0 = 0;
    uint32_t height = 0;
};

// Constant buffer 0 of fixed_fragment(): the environment colour of each unit, the fog colour, the alpha reference in x
constexpr uint32_t kFixedFogSlot = abi::kPipeFixedUnits, kFixedAlphaSlot = kFixedFogSlot + 1, kFixedSlots = kFixedAlphaSlot + 1;
// steps: alpha_test_steps() of the target, the reference value is converted to its fixed point
void fixed_constants(const pipe::Fixed& f, float (*out)[4], float steps);

// Largest fixed-point alpha of colour target fmt the alpha test compares in (GL 4.6 compatibility section 17.3.2):
// 2^m - 1 of m = max(alpha bits, 8) (the spec's minimum is 2; 8 as common hardware), 255 without a target; negated
// 2^(m - 1) - 1 when signed normalized; 0 for floating point
float alpha_test_steps(abi::PipeFmt fmt);

// The fragment stage of GL 1.3 with ARB_texture_env_crossbar (sections 3.8.13 to 3.10, 4.1.4): texture environments of
// the units in the mask `units`, sampling tex[u] (targets, depth comparison), colour sum, fog and alpha test.
// Inputs: kColor 0 and 1, kTexCoord u, kFog (the factor in x). False: an environment without a GL formula (kBump).
bool fixed_fragment(const pipe::Fixed& f, uint32_t units, const pipe::TexBinding* tex, shader::Module& out, float steps);

// Whether fixed_fragment() has the units of st
bool sw_pipe_fixed_ok(const pipe::State& st, uint32_t units);

// Draws t with st.ff, the targets, depth/stencil, blend, logic operation, colour mask, scissor and polygon stipple of st,
// sampling the units in `units` of st.tex[1]. st is a copy of the caller, which this changes; its Mem ranges are CPU
// addresses.
bool sw_pipe_fixed_draw(pipe::State& st, uint32_t units, const FixedTris& t);

// Drops the cached programs
void sw_pipe_fixed_reset();

} // namespace gpu::sw
