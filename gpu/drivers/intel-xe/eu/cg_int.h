// Intel Gen12 shader compiler internals: EU instructions with virtual GRF operands
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/intel-xe/eu/cg.h"
#include "drivers/intel-xe/eu/eu.h"

namespace fb::xe::eu::cg {

using gpu::Vec;

inline constexpr uint32_t kNoV = 0xffffffffu;

inline constexpr uint32_t kFirstGrf = 2;          // g0 and g1 hold thread state for the whole program
inline constexpr uint32_t kMaxScratch = 2u << 20; // bytes per thread

// One EU instruction; the nr of an operand with a virtual register counts GRFs from its start until allocation.
struct VInst {
    Inst i;
    uint32_t vd = kNoV, vs[3] = {kNoV, kNoV, kNoV};
    bool partial = false; // leaves parts of the GRFs it writes unchanged whatever the channel mask: the def also reads
};
bool def_reads(const VInst& v);
const char* blocks_of(const Vec<VInst>& code, Vec<CfgBlock>& bl, Vec<CfgEdge>& edges, Vec<uint32_t>& block_of);

// Graph colouring allocation of the virtual registers (size in GRFs each) to GRFs below hi. Payload registers below
// payload are free after their last use; entry-live registers are zeroed. Values that find no register live in scratch
// memory, appended to scratch. kNoRoom when the payload leaves no registers to spill with.
const char* allocate(Vec<VInst>& code, const Vec<uint8_t>& size, uint32_t payload, uint32_t hi, uint32_t& scratch,
                     uint32_t& spilled);
inline constexpr const char kNoRoom[] = "thread payload leaves too few registers";

struct Spill {
    static constexpr uint32_t kEntries = 5; // three sources, a destination and one to keep
    static constexpr uint32_t regs(uint32_t unit) { return kEntries * unit + unit; }
    uint32_t unit = 1, first = 0;  // entry size, first register of the cache; the message header follows the entries
    uint32_t base = 0, bytes = 0;  // scratch area
    Vec<uint32_t> slot;            // byte offset per register, kNoV when it has a GRF
};
const char* insert_spills(Vec<VInst>& code, const Vec<uint8_t>& size, const Spill& sp);

// compile() returning the final instruction list (after scoreboard lowering) for host tests.
const char* compile_program(const gpu::shader::Module& m, const CgOptions& o, Program& p, Vec<Inst>* list);

} // namespace fb::xe::eu::cg
