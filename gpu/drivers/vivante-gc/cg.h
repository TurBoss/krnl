// Vivante GC shader compiler: shared shader IR to GC instructions
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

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
    bool ints() const { return halti >= 2; }       // integer types and opcodes, booleans 0 / ~0
    bool immediates() const { return halti >= 2; } // inline immediates in register group 7
};
ShaderLimits shader_limits(const Ident& id);

// Compiled vertex or fragment shader. Temps: inputs first (vertex attributes from t0, fragment shaders t0 = the
// position and the varyings from t1), then outputs, the module's temps and scratch registers.
struct Shader {
    gpu::shader::Stage stage = gpu::shader::Stage::kVertex;
    gpu::Vec<uint32_t> code; // 4 words per instruction
    uint32_t temps = 0;
    // Uniforms in vec4s: constant buffers at cbuf_base (in the order of Module::cbufs), then the immediates
    gpu::Vec<uint32_t> cbuf_base;
    uint32_t imm_base = 0;
    gpu::Vec<uint32_t> imm; // 4 words per vec4
    uint32_t uniforms = 0;
    gpu::Vec<uint8_t> in_reg, out_reg; // temp of each Module input and output
    bool kills = false;

    uint32_t instructions() const { return static_cast<uint32_t>(code.size() / 4); }
};

// Changes of the pipe that the shader takes over: the PA clips z to [0, w] (D3D), GL's [-w, w] becomes (z + w) / 2;
// the PE stores A8R8G8B8, targets in R/B order get the colour swapped
struct CgOptions {
    bool clip_halfz = false; // vertex shader: GL depth range to the PA's
    bool swap_rb = false;    // fragment shader: colour .zyxw
};

// nullptr when done, else why the module does not compile for these cores
const char* cg_compile(const ShaderLimits& lim, const gpu::shader::Module& m, Shader& out, const CgOptions& opt = {});

} // namespace fb::viv
