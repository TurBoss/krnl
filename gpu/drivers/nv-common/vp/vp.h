// NV40-format vertex program compiler: krnl shader IR to vertex programs of Tegra 2/3 GR3D and NV4x
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

#include "core/shader/ir.h"
#include "core/vec.h"

// The NV40 vertex program encoding: 128-bit instructions with a vector and a scalar operation, up to 32 temps,
// 16 attributes, vec4 constants and output registers as the Target says. It has no integers: integer IR values
// are kept as floats and stay exact within +-2^24; booleans are 1.0 / 0.0.
namespace fb::nv::vp {

constexpr uint32_t kAttribs = 16, kTemps = 32;
constexpr uint32_t kPositionExport = 0, kPointSizeExport = 1; // point size in .x, right after the position

// How module outputs take output registers
enum class Outputs : uint8_t {
    kList, // position 0, point size 1 when written, the others in module order after them (Tegra)
    // NV4x result registers (nouveau nv40_vertprog.h:95-104): position 0, colours 1-2, back colours 3-4, fog 5 .x,
    // point size 6 .x, clip distances 0-2 in 5 .yzw and 3-5 in 6 .yzw, texcoords from 7, see texcoord_reg()
    kNv40,
    // NV3x (nouveau nv30_vertprog.h:131-139): position 0, back colours 1-2, colours 3-4, fog 5 .x, point size 6 .x,
    // texcoords from 8, clip distance d in 17 + d .x
    kNv30,
};
// Instruction word layout: NV40 (Tegra, NV4x) or NV30 (nouveau nv30_vertprog.h:63-171)
enum class Isa : uint8_t { kNv40, kNv30 };
struct Target {
    uint32_t insns, consts, exports;
    uint8_t branch_bits; // width of the branch and call address
    Outputs outputs;
    uint8_t texcoords;   // kNv40, kNv30: texcoord result registers
    Isa isa;
    uint8_t temps;       // allocatable temps
    bool saturate;       // results clamp to [0, 1] in the instruction
};
inline constexpr Target kTegra{256, 256, 16, 8, Outputs::kList, 0, Isa::kNv40, 32, true};
// 512 instructions and 468 constants: nouveau nv30_screen.c (PIPE_SHADER_CAP_MAX_INSTRUCTIONS, const buffer size)
inline constexpr Target kNv40{512, 468, 17, 9, Outputs::kNv40, 10, Isa::kNv40, 32, true};
// NV_vertex_program2: 16 temps, the last one the scratch register of condition updates; no saturation
inline constexpr Target kNv30{256, 256, 23, 9, Outputs::kNv30, 8, Isa::kNv30, 15, false};

constexpr uint8_t kNv40Fog = 5, kNv40PointSize = 6, kNv40Tex = 7, kNv30Tex = 8, kNv30Clip = 17, kNoTexcoord = 0xff;
// Texcoord of a varying: fixed-function texcoord n in n, generic varying g from the last one down, so that both
// shader stages place them alike without linking. kNoTexcoord when they collide or run out.
constexpr uint8_t texcoord_of(gpu::shader::Sem sem, uint8_t index, uint8_t texcoords) {
    if (sem == gpu::shader::Sem::kTexCoord) return index < texcoords ? index : kNoTexcoord;
    if (sem == gpu::shader::Sem::kGeneric) return index < texcoords ? static_cast<uint8_t>(texcoords - 1 - index) : kNoTexcoord;
    return kNoTexcoord;
}
// NV40_3D_VP_RESULT_EN bits (nouveau nvfx_vertprog.c:258-262, nvfx_fragprog.c:881-914)
constexpr uint32_t result_en_texcoord(uint8_t tc) { return tc < 8 ? 0x4000u << tc : 0x1000u << (tc - 8); }
constexpr uint32_t kResultEnClip0 = 1u << 6;

// Constant slot: the driver uploads slot i to VP constant i (from address 0) before the draw
enum class ConstKind : uint8_t {
    kUniform,    // vec4 `index` of constant buffer `buf`; components in `to_float` hold i32 the upload converts to float
    kImmediate,  // value[] as float bits
    kInstanceId, // the draw's instance id (from 0) as float in .x, 0 elsewhere; changes per instance
};
struct Const {
    ConstKind kind = ConstKind::kImmediate;
    uint8_t to_float = 0; // bit c: component c
    uint16_t buf = 0;
    uint32_t index = 0;
    uint32_t value[4] = {};
};

// Export register e holds output (sem, index) of the module; export 0 is the position, export 1 the point size
// when the shader writes it, the others follow without gaps in the order of Module::outputs.
struct Export {
    gpu::shader::Sem sem = gpu::shader::Sem::kGeneric;
    uint8_t index = 0;
    uint8_t mask = 0;     // components written (bit 0 = x)
    bool clamped = false; // every write was clamped to [0, 1]
    // Clip distances clip .. clip + clip_n - 1 in components clip_comp .. (of those written): kNv40 .yzw, the
    // output in .x if any; kNv30 .x
    uint8_t clip = 0xff, clip_comp = 0, clip_n = 0;
};

struct Program {
    // Instruction i is words[4i..4i+3], word 0 holding bits 127..96: the upload order of the VP instruction memory
    gpu::Vec<uint32_t> words;
    gpu::Vec<Const> consts; // slot list from slot 0
    // Attribute register a is the generic input of location a. int_attribs: read as integers, which the vertex
    // fetch converts to floats without normalizing (the shader expects their value, not raw bits)
    uint16_t attribs = 0, int_attribs = 0;
    gpu::Vec<Export> exports; // index = export register, entries 0 .. exports.size() - 1
    uint32_t exports_written = 0;
    uint32_t result_en = 0; // kNv40: result registers the program writes, as NV40_3D_VP_RESULT_EN
    uint8_t clip_dists = 0; // clip distances written, in hardware slots
    uint8_t clip_src = 0;   // clip distances the module writes (kNv40, kNv30)
    uint8_t clip_keep = 0;  // of them those in hardware slots, packed in order
    bool writes_psize = false;
    uint32_t insns() const { return static_cast<uint32_t>(words.size() / 4); }
};

// Attributes the vertex fetch has no type for, fetched as integers and normalized in the program (2 bits per location)
enum : uint32_t { kFixNone, kFixSnorm8x4, kFixUnorm16x2, kFixUnorm16x4 }; // from U8_USCALED, V16_SSCALED, V16_SSCALED
constexpr uint32_t attr_fix(uint32_t fix, uint32_t loc) { return fix >> (2 * loc) & 3u; }

// Fails with a reason in *why for what the hardware cannot run exactly; out is undefined then.
// clip_keep: the module's clip distances (at most 6) that take hardware slots 0-5 in their order, the others are dropped
// attr_fixes: kFix* of each attribute location
bool compile(const gpu::shader::Module& vs, const Target& t, Program& out, const char** why, uint8_t clip_keep = 0x3f,
             uint32_t attr_fixes = 0);

} // namespace fb::nv::vp
