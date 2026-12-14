// Intel Gen12 shader compiler internals: EU instructions with virtual GRF operands
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/intel-xe/eu/cg.h"
#include "drivers/intel-xe/eu/eu.h"

namespace fb::xe::eu::cg {

using gpu::Vec;

inline constexpr uint32_t kNoV = 0xffffffffu;

// One EU instruction; operands with a virtual register (one GRF each) get their nr at allocation time.
struct VInst {
    Inst i;
    uint32_t vd = kNoV, vs[3] = {kNoV, kNoV, kNoV};
    bool partial = false; // writes only part of the register or only some channels: the def also reads
};

// Graph colouring allocation of the virtual registers to GRFs [lo, hi); entry-live registers are zeroed.
// Rewrites the operands and returns the highest register used + 1 in grfs.
const char* allocate(Vec<VInst>& code, uint32_t nv, uint32_t lo, uint32_t hi, uint32_t& grfs);

// compile() returning the final instruction list (after scoreboard lowering) for host tests.
const char* compile_program(const gpu::shader::Module& m, const CgOptions& o, Program& p, Vec<Inst>* list);

} // namespace fb::xe::eu::cg
