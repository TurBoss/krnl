// NVIDIA Tegra 2/3 GR3D vertex program compiler: krnl shader IR to vertex processor programs
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

#include "core/shader/ir.h"
#include "core/vec.h"

// The vertex processor (VP) runs the NV40 vertex program encoding: 128-bit instructions with a vector and a
// scalar operation, 32 temps, 16 attributes, 16 exports, 256 vec4 constants. It has no integers: integer IR values
// are kept as floats and stay exact within +-2^24; booleans are 1.0 / 0.0.
namespace fb::tegra::vp {

constexpr uint32_t kMaxInsns = 256, kConsts = 256, kAttribs = 16, kExports = 16, kTemps = 32;
constexpr uint32_t kPositionExport = 0, kPointSizeExport = 1; // point size in .x, right after the position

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
};

struct Program {
    // Instruction i is words[4i..4i+3], word 0 holding bits 127..96: the upload order of the VP instruction memory
    gpu::Vec<uint32_t> words;
    gpu::Vec<Const> consts; // slot list from slot 0
    // Attribute register a is the generic input of location a. int_attribs: read as integers, which the vertex
    // fetch converts to floats without normalizing (the shader expects their value, not raw bits)
    uint16_t attribs = 0, int_attribs = 0;
    gpu::Vec<Export> exports; // index = export register, entries 0 .. exports.size() - 1
    uint16_t exports_written = 0;
    bool writes_psize = false;
    uint32_t insns() const { return static_cast<uint32_t>(words.size() / 4); }
};

// Fails with a reason in *why for what the hardware cannot run exactly; out is undefined then.
bool compile(const gpu::shader::Module& vs, Program& out, const char** why);

} // namespace fb::tegra::vp
