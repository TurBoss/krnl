// NV40-format vertex program compiler: low-level code between instruction selection, register allocation and encoding
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

#include "core/vec.h"
#include "drivers/nv-common/vp/isa.h"
#include "drivers/nv-common/vp/vp.h"

// One LIR instruction is one vector or scalar operation, a branch or a label. Registers are virtual until
// allocate() replaces them by temps; component c of a register stays component c of its temp.
namespace fb::nv::vp::lir {

constexpr uint32_t kNone = 0xffffffffu;

enum class File : uint8_t { kNone, kReg, kAttr, kConst, kImm };

struct Opnd {
    File file = File::kNone;
    uint8_t swz = isa::kSwzId; // IR order
    bool neg = false, abs = false;
    bool rel = false;          // kConst: plus A0.x
    uint32_t index = 0;        // register, attribute or constant slot
    uint32_t imm[4] = {};      // kImm: float bits read at each position, until legalize() gives it a slot
};

enum class Kind : uint8_t { kVec, kSca, kBra, kLabel };

struct Inst {
    Kind kind = Kind::kVec;
    uint8_t op = 0;                 // isa::VecOp or isa::ScaOp
    Opnd s[3];                      // A, B, C; scalar operations read C
    uint32_t dst = kNone;           // register
    uint8_t mask = 0;               // components written, of dst, the export, the condition or A0 (ARL)
    uint8_t exp = isa::kNoExport;
    bool sat = false, cc_set = false, pred = false;
    bool partial = false;           // predicated write that keeps the other values of dst alive
    uint8_t cond = isa::kTr, cc_swz = isa::kSwzId;
    uint32_t label = 0;             // kBra target, kLabel id
};

struct Code {
    gpu::Vec<Inst> insts;
    uint32_t regs = 0, labels = 0;
};

constexpr bool flow(const Inst& in) { return in.kind == Kind::kBra || in.kind == Kind::kLabel; }
constexpr bool uses_c(const Inst& in) {
    return in.kind == Kind::kSca || (in.kind == Kind::kVec && (in.op == isa::kVAdd || in.op == isa::kVMad));
}

// Positions of source k the operation reads, before its swizzle
inline uint8_t need(const Inst& in, uint32_t k) {
    if (in.kind == Kind::kSca) return k != 2 ? 0 : in.op == isa::kSMov ? in.mask : 1;
    if (in.kind != Kind::kVec) return 0;
    switch (in.op) {
    case isa::kVMov: case isa::kVFrc: case isa::kVFlr: case isa::kVSsg: case isa::kVArl: return k == 0 ? in.mask : 0;
    case isa::kVAdd: return k != 1 ? in.mask : 0;
    case isa::kVMad: return in.mask;
    case isa::kVDp3: return k < 2 ? 0x7 : 0;
    case isa::kVDp4: return k < 2 ? 0xf : 0;
    default: return k < 2 ? in.mask : 0;
    }
}
// Components of a register a source reads
inline uint8_t comps(const Opnd& o, uint8_t positions) {
    uint8_t m = 0;
    for (uint32_t p = 0; p < 4; ++p)
        if (positions >> p & 1) m |= static_cast<uint8_t>(1u << ((o.swz >> (2 * p)) & 3));
    return m;
}
constexpr bool writes_reg(const Inst& in) {
    return in.dst != kNone && (in.kind == Kind::kSca || (in.kind == Kind::kVec && in.op != isa::kVArl));
}

bool allocate(Code& code, uint32_t temps, const char** why);
bool emit(const Code& code, const Target& t, Program& out, const char** why);

} // namespace fb::nv::vp::lir
