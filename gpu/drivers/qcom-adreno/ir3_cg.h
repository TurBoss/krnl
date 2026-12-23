// Adreno a6xx/a7xx ir3 code generator for compute shaders of the shared shader IR
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/shader/ir.h"
#include "drivers/qcom-adreno/cs.h"
#include "drivers/qcom-adreno/ir3_isa.h"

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

// The constant upload at c0: const_vec4 vec4s, which fill_consts() writes
struct Compiled {
    gpu::Vec<uint32_t> words; // two per instruction, padded with nops to prog.instrlen * cs::kInstrUnit
    uint32_t instrs = 0;      // instructions up to and including end
    cs::Program prog;         // iova and the private memory fields are left to the caller
    uint32_t const_vec4 = 0;
    gpu::Vec<CbufRange> cbufs;
    gpu::Vec<SbufBinding> sbufs;
    uint32_t groups_slot = kNoSlot; // c[groups_slot] = (workgroup counts x, y, z, 0)
    uint32_t imm_slot = 0;          // c[imm_slot] onwards: imm words
    gpu::Vec<uint32_t> imm;
    uint32_t local_size[3] = {1, 1, 1};
    bool barrier = false;
};

// Values for fill_consts(), indexed like Compiled::cbufs and Compiled::sbufs
struct ConstInputs {
    const uint8_t* const* cbuf = nullptr;
    const uint32_t* cbuf_bytes = nullptr;
    const uint64_t* sbuf_iova = nullptr;
    const uint64_t* sbuf_bytes = nullptr;
    uint32_t groups[3] = {1, 1, 1};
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

// Translates a validated compute module. Other stages and unsupported operations fail with *err set.
bool compile(const gpu::shader::Module& m, Gen gen, Compiled& out, const char** err = nullptr);
bool compile(const gpu::shader::Module& m, Gen gen, const Limits& lim, Compiled& out, const char** err = nullptr);

// Builds the const_vec4 * 4 words cs::Dispatch::consts loads at c0
bool fill_consts(const Compiled& c, const ConstInputs& in, gpu::Vec<uint32_t>& out);

} // namespace fb::adreno::ir3
