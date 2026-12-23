// Adreno 7xx compute dispatch command stream
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include <stdint.h>

#include "common/vec.h"

namespace fb::adreno::cs {

constexpr uint32_t kInstrUnit = 16;        // instructions per SP_CS_INSTR_SIZE unit
constexpr uint32_t kInstrCacheUnits = 127; // a7xx instruction cache, in those units
constexpr uint32_t kMaxConstVec4 = 512;
constexpr uint32_t kMaxSharedBytes = 32 * 1024;
constexpr uint32_t kMaxLocalInvocations = 1024;
constexpr uint32_t kMaxBranchStack = 64;
constexpr uint32_t kProgramAlign = 32;

// A compiled compute program, as the code generator describes it
struct Program {
    uint64_t iova = 0;      // instructions in GPU memory
    uint32_t instrlen = 0;  // in kInstrUnit instructions
    uint32_t full_regs = 0; // footprint: highest full register + 1
    uint32_t half_regs = 0;
    uint32_t branchstack = 0;
    bool merged_regs = true;
    bool thread128 = false; // double wave size
    bool early_preamble = false;
    uint32_t constlen = 0; // vec4, multiple of 4
    uint32_t local_id_reg = 0xfc; // register id of gl_LocalInvocationID, 0xfc: none
    uint32_t wg_id_reg = 0xfc;    // register id of gl_WorkGroupID (a shared register), 0xfc: none
    uint32_t shared_bytes = 0;
    uint32_t ntex = 0, nsamp = 0, nuav = 0;
    uint32_t bindless = 0; // reg::kXsConfigBindless* bits
    // Private memory: per fiber bytes, per SP total, and the buffer for all SPs
    uint32_t pvt_per_fiber = 0, pvt_per_sp = 0;
    uint64_t pvt_iova = 0;
    bool pvt_per_wave = true;
    bool linear_dispatch = false; // work items in linear instead of tiled order
};

struct Ubo {
    uint64_t iova = 0;
    uint32_t bytes = 0;
};

struct Dispatch {
    uint32_t local[3] = {1, 1, 1};
    uint32_t groups[3] = {1, 1, 1};
    const uint32_t* consts = nullptr; // loaded at c0, vec4 units
    uint32_t const_vec4 = 0;
    const Ubo* ubos = nullptr;
    uint32_t ubo_count = 0;
    uint64_t bindless[8] = {}; // descriptor sets of 64 byte descriptors, 0: unused
    uint64_t border = 0;       // border colour table, 128 byte aligned, 0: none
};

// Appends the dispatch to an IB; false for a program or dispatch the hardware cannot run
bool emit(usr::Vec<uint32_t>& ib, const Program& p, const Dispatch& d);

} // namespace fb::adreno::cs
