// Adreno a6xx/a7xx ir3 code generator for vertex, fragment and compute shaders of the shared shader IR
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/shader/ir.h"
#include "drivers/qcom-adreno/cs.h"
#include "drivers/qcom-adreno/ir3_isa.h"
#include "drivers/qcom-adreno/prog.h"
#include "drivers/qcom-adreno/vfd.h"

namespace fb::adreno::ir3 {

constexpr uint32_t kNoSlot = 0xffffffffu;

// Hardware inputs: gl_LocalInvocationID in r0.xyz, gl_WorkGroupID in the shared r48.xyz
constexpr uint32_t kLocalIdReg = 0;
constexpr uint32_t kWorkGroupIdReg = 48 * 4;

// c[slot .. slot + vec4s) hold constant buffer `binding`, zero padded
struct CbufRange {
    uint16_t binding = 0;
    uint32_t vec4s = 0, slot = 0;
};

// c[slot] = (address low, address high, complete dwords capped at 2^30, 0) of storage buffer `binding`
struct SbufBinding {
    uint8_t binding = 0;
    bool writes = false;
    uint32_t slot = 0;
};

// Varying slots (prog::VsOutput::slot, prog::FsInput::slot): kGeneric n -> n (n < 128), then the
// fixed-function and system varyings. kNoVarying for semantics that are no varying.
constexpr uint8_t kNoVarying = 0xff;
uint8_t varying_slot(gpu::shader::Sem sem, uint8_t index);

// The constant upload at c0: const_vec4 vec4s, which fill_consts() writes. Vertex and fragment shaders
// use the same layout as compute shaders; draw::Stage::consts loads it per stage.
//
// Textures (all stages): IR sampler unit n samples texture descriptor n with sampler n of the stage's
// tex::emit tables (non-bindless, units 0..15); prog.ntex = prog.nsamp = highest declared unit + 1. Shadow
// targets need desc::Sampler::compare, kRect / kShadowRect desc::Sampler::unnormalized.
struct Compiled {
    gpu::Vec<uint32_t> words; // two per instruction, padded with nops to prog.instrlen * cs::kInstrUnit
    uint32_t instrs = 0;      // instructions up to and including end
    cs::Program prog;         // iova and the private memory fields are left to the caller
    uint32_t const_vec4 = 0;
    gpu::Vec<CbufRange> cbufs;
    gpu::Vec<SbufBinding> sbufs;
    uint32_t groups_slot = kNoSlot; // c[groups_slot] = (workgroup counts x, y, z, 0)
    uint32_t coord_slot = kNoSlot;  // c[coord_slot] = (FragCoord.y scale, offset, 0, 0), gpu::pipe::coord_rows
    uint32_t imm_slot = 0;          // c[imm_slot] onwards: imm words
    gpu::Vec<uint32_t> imm;
    uint32_t local_size[3] = {1, 1, 1};
    bool barrier = false;
    // Vertex shaders: the attributes the VFD loads (draw::Inputs::attribs) and the varyings
    gpu::Vec<vfd::Input> attribs;
    gpu::Vec<prog::VsOutput> outputs;
    // Fragment shaders: the varyings, at component locations 0 .. total_in
    gpu::Vec<prog::FsInput> inputs;
    bool kills = false; // fragment shader discards
    // Register and system value fields; the pointer fields are filled by vs_program() / fs_program()
    prog::Vs vs;
    prog::Fs fs;
};

// Copies of c.vs / c.fs with prog = c.prog (iova still to set) and the pointers at c's vectors: valid
// while c lives and is not changed
prog::Vs vs_program(const Compiled& c);
prog::Fs fs_program(const Compiled& c);

// Values for fill_consts(), indexed like Compiled::cbufs and Compiled::sbufs
struct ConstInputs {
    const uint8_t* const* cbuf = nullptr;
    const uint32_t* cbuf_bytes = nullptr;
    const uint64_t* sbuf_iova = nullptr;
    const uint64_t* sbuf_bytes = nullptr;
    uint32_t groups[3] = {1, 1, 1};
    float coord_scale = 1.0f, coord_offset = 0.0f;
};

// Occupancy parameters of a device (Mesa freedreno_devices.py): workgroups with a barrier must have all
// their waves of 64 fibers resident, which bounds the registers per fiber
struct Limits {
    uint32_t reg_size_vec4 = 96;
    uint32_t wave_granularity = 2;
    uint32_t max_waves = 16;
    uint32_t branchstack_size = 256;
    uint32_t shared_bytes = 32768;
};
// a7xx: a730/a740/a750; a6xx: the smallest register file of the a6xx gen1 parts above a612
Limits default_limits(Gen gen);

// Translates a vertex, fragment or compute module. Other stages and unsupported operations fail with *err set.
// Vertex shaders: constlen at least 8, fragment shaders at least 4 (Mesa ir3_compiler_nir.c); the caller
// keeps the sum of both stages' constlen within 640 vec4 (Mesa max_const_pipeline).
bool compile(const gpu::shader::Module& m, Gen gen, Compiled& out, const char** err = nullptr);
bool compile(const gpu::shader::Module& m, Gen gen, const Limits& lim, Compiled& out, const char** err = nullptr);

// Builds the const_vec4 * 4 words cs::Dispatch::consts loads at c0
bool fill_consts(const Compiled& c, const ConstInputs& in, gpu::Vec<uint32_t>& out);

} // namespace fb::adreno::ir3
