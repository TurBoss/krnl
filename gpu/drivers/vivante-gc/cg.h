// Vivante GC shader compiler: shared shader IR to GC instructions
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/pipe.h"
#include "core/shader/ir.h"
#include "core/vec.h"
#include "drivers/vivante-gc/hwdb.h"

namespace fb::viv {

// What the shader cores of a generation offer (Mesa etnaviv_compiler.c:33-85, etnaviv_asm.c:30-75)
struct ShaderLimits {
    int halti = -1;
    uint32_t temps = 64, uniforms = 168, instructions = 256, varyings = 8;
    bool sign_floor_ceil = false, sqrt_trig = false, fast_transcendentals = false;
    bool one_const_limit = true;
    uint32_t fs_units = 8, vs_units = 4, vs_sampler_base = 8; // sampler units, TEX_ID of vertex unit 0
    bool ints() const { return halti >= 2; }       // integer types and opcodes, booleans 0 / ~0
    bool immediates() const { return halti >= 2; } // inline immediates in register group 7
};
ShaderLimits shader_limits(const Ident& id);

// Compiled vertex or fragment shader. Temps: inputs first (vertex attributes from t0, fragment shaders t0 = the
// position and the varyings from t1), then outputs, the module's temps and scratch registers.
struct Shader {
    static constexpr uint8_t kNoReg = 0xff;
    gpu::shader::Stage stage = gpu::shader::Stage::kVertex;
    gpu::Vec<uint32_t> code; // 4 words per instruction
    uint32_t temps = 0;
    // Uniforms in vec4s: constant buffers at cbuf_base (in the order of Module::cbufs), the uniform inputs from
    // in_uniform_base (CgOptions::uniform_inputs in input order), then the immediates
    gpu::Vec<uint32_t> cbuf_base;
    uint32_t in_uniform_base = 0, imm_base = 0;
    gpu::Vec<uint32_t> imm; // 4 words per vec4
    uint32_t uniforms = 0;
    gpu::Vec<uint8_t> in_reg, out_reg; // temp of each Module input and output; kNoReg for uniform inputs
    bool kills = false;

    uint32_t instructions() const { return static_cast<uint32_t>(code.size() / 4); }
};

// Changes of the pipe that the shader takes over: the PA clips z to [0, w] (D3D), GL's [-w, w] becomes (z + w) / 2;
// the PE stores A8R8G8B8, targets in R/B order get the colour swapped
struct CgOptions {
    bool clip_halfz = false; // vertex shader: GL depth range to the PA's
    bool swap_rb = false;    // fragment shader: colour .zyxw
    uint32_t uniform_inputs = 0; // vertex shader: inputs (bit per Module input) read from uniforms, not fetched
    bool front_ccw = false;  // fragment shader: front faces are counter-clockwise
    bool two_side = false;   // fragment shader: colour inputs take varyings of the back colours on back faces
    float psize_max = 0.0f;  // vertex shader: point size clamped to [1, psize_max], 0: not
    uint32_t tex[gpu::pipe::kMaxUnits] = {}; // per sampler unit of the module: kTex* below
};

// What the shader does for the TE (Mesa etnaviv_nir_lower_texture.c: nir_lower_tex_shadow, swizzle_result): bits 0-11
// the result components from the texel, 3 bits each (0-3 x-w, 4 zero, 5 one) with kTexSwizzle; the reference to src2
// and TEXLDLPCF for TEXLDL with kTexHwCompare; the compare in the shader (PipeCompare in bits 16-18) with kTexCompare
constexpr uint32_t kTexSwizzle = 1u << 12, kTexHwCompare = 1u << 13, kTexCompare = 1u << 14;
constexpr uint32_t tex_swizzle(const uint8_t s[4]) {
    return kTexSwizzle | s[0] | uint32_t{s[1]} << 3 | uint32_t{s[2]} << 6 | uint32_t{s[3]} << 9;
}

// nullptr when done, else why the module does not compile for these cores
const char* cg_compile(const ShaderLimits& lim, const gpu::shader::Module& m, Shader& out, const CgOptions& opt = {});

} // namespace fb::viv
