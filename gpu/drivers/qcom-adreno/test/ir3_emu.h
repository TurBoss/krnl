// Host emulator of ir3 compute waves for the code generator tests
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

// Runs decoded instructions on waves of 64 fibers with per-fiber program counters. Besides results it
// checks the rules the hardware does not enforce: delays and (ss)/(sy) as Mesa's ir3_legalize.c
// models them, (jp) on every point where parked fibers rejoin, the branch stack depth, the register
// footprint and the bounds of every const, register and memory access.

#pragma once

#include "drivers/qcom-adreno/ir3_isa.h"

#include <cstdint>
#include <string>
#include <vector>

namespace ir3emu {

using fb::adreno::ir3::Gen;
using fb::adreno::ir3::Instr;

struct Buffer {
    uint64_t iova = 0;
    std::vector<uint8_t>* data = nullptr;
};

struct Group {
    const std::vector<uint32_t>* consts = nullptr; // c0 onwards, constlen * 4 scalars
    uint32_t constlen = 0;                         // vec4
    uint32_t full_regs = 0;                        // vec4 per fiber
    uint32_t branchstack = 0;
    uint32_t local[3] = {1, 1, 1}, id[3] = {0, 0, 0};
    uint32_t local_id_reg = 0xfc, wg_id_reg = 0xfc; // scalar numbers, 0xfc: not written
    std::vector<Buffer> buffers;
    std::vector<uint8_t>* shared = nullptr;
    uint64_t seed = 1; // register garbage, fiber placement and SFU errors
};

struct Stats {
    uint64_t instrs = 0, waves = 0, fibers = 0;
    uint32_t max_parked = 0; // distinct parked program counters
    uint64_t divergent = 0;  // instructions run with a partial mask
};

class Emu {
public:
    // Decodes up to and including end; padding after it must be canonical nops
    bool load(const uint32_t* words, size_t n, Gen gen, std::string& err);
    bool run(const Group& g, Stats& st, std::string& err);
    const std::vector<Instr>& code() const { return code_; }

private:
    Gen gen_ = Gen::kA7xx;
    std::vector<Instr> code_;
};

} // namespace ir3emu
