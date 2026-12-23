// Adreno ir3 code generator: virtual instructions shared by lowering, allocation and emission
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/qcom-adreno/ir3_cg.h"

namespace fb::adreno::ir3::cg {

constexpr uint32_t kNoV = 0xffffffffu;
constexpr uint32_t kFullScalars = 48 * 4; // r0.x..r47.w; r48-r55 are shared, r61 a0, r62 p0

// Operand kinds: virtual register (element off of a wide one), physical register number,
// const scalar, immediate, const relative to a0.x, element of a virtual register relative to a0.x
enum class K : uint8_t { kNone, kV, kR, kC, kI, kRelC, kRelV };

struct Opnd {
    K k = K::kNone;
    bool neg = false, abs = false;
    bool half = false; // kV: the low half register of the scalar
    uint32_t n = 0;    // kV/kRelV: virtual register, kR: register number, kC/kRelC: const scalar
    uint32_t off = 0;  // kV/kRelV: element
    int32_t imm = 0;   // kI value, kRelC offset added to n
};

inline Opnd V(uint32_t v, uint32_t off = 0) { Opnd o; o.k = K::kV, o.n = v, o.off = off; return o; }
inline Opnd R(uint32_t num) { Opnd o; o.k = K::kR, o.n = num; return o; }
inline Opnd C(uint32_t num) { Opnd o; o.k = K::kC, o.n = num; return o; }
inline Opnd I(int32_t v) { Opnd o; o.k = K::kI, o.imm = v; return o; }

// kKeep: no instruction, keeps s[0] alive up to its position (outputs read by end)
struct VInst {
    enum Kind : uint8_t { kOp, kLabel, kBr, kJump, kEnd, kKeep };
    Kind kind = kOp;
    Instr in;     // opcode and fields; operands are taken from d and s
    Opnd d, s[4]; // in Instr order: dst[0], src[0..3]
    uint8_t sn[4] = {1, 1, 1, 1}; // consecutive scalars each GPR source reads (cat5 vectors, bary.f ij)
    uint8_t dmask = 1;            // scalars written from d on: bit c is d + c
    bool glue = false;            // second half of a pair that is synchronized as one instruction
    uint32_t label = 0;
};

struct VReg {
    uint16_t width = 1, align = 1;
    uint32_t fixed = kNoV; // precoloured scalar
    uint32_t phys = kNoV;
    uint32_t limit = kFullScalars; // scalars below it; half registers alias r0-r31 only (Mesa ir3_ra.h)
    bool var = false;      // an IR variable: zeroed at entry when read before written
};

struct Prog {
    Gen gen = Gen::kA7xx;
    gpu::Vec<VInst> code;
    gpu::Vec<VReg> vregs;
    uint32_t labels = 0;
    uint32_t inits = 0; // instructions at the start that set up inputs
};

// Liveness and linear scan allocation of all virtual registers to r0..r47
bool allocate(Prog& p, uint32_t limit, uint32_t& scalars, const char** err);
// Final instructions with delays, sync flags, (jp) and branch offsets; fills words, instrs, instrlen and branchstack
bool emit(const Prog& p, Compiled& out, const char** err);

// Instruction classes of the delay and sync rules (Mesa ir3.h, ir3_legalize.c)
inline uint32_t category(Op op) {
    if (op <= Op::kBall) return 0;
    if (op <= Op::kMovmsk) return 1;
    if (op <= Op::kMsad) return 2;
    if (op <= Op::kWmmAccu) return 3;
    if (op <= Op::kHexp2) return 4;
    if (op <= Op::kQuadDiag) return 5;
    if (op <= Op::kRayIntersection) return 6;
    return 7;
}
inline bool is_branch(Op op) { return op == Op::kJump || (op >= Op::kBr && op <= Op::kBall); }
inline bool is_local_load(Op op) { return op == Op::kLdl || op == Op::kLdlw || op == Op::kLdlv || op == Op::kAtomicL; }
inline bool is_store(Op op) {
    return op == Op::kStg || op == Op::kStl || op == Op::kStp || op == Op::kStlw || op == Op::kStibB || op == Op::kStc;
}
// Results waited for with (ss): SFU, local memory loads and atomics
inline bool ss_producer(Op op) { return category(op) == 4 || op == Op::kGetfiberid || is_local_load(op) || op == Op::kShfl; }
// Results waited for with (sy): texture, other loads and atomics
inline bool sy_producer(Op op) {
    const uint32_t c = category(op);
    return (c == 5 && op != Op::kTcinv) || (c == 6 && !is_store(op) && !ss_producer(op) && op != Op::kGetfiberid);
}
// Mesa count_instruction(): instructions that take an issue cycle of the ALU pipeline
inline bool counts_cycle(Op op) {
    const uint32_t c = category(op);
    return (c >= 1 && c <= 3) || (c == 0 && !is_branch(op));
}

struct Delays {
    uint32_t alu_to_alu, non_alu, cat3_src2;
};
// Mesa ir3_compiler.c: a7xx 2/5/1, earlier 3/6/2
inline Delays delays(Gen g) { return g >= Gen::kA7xx ? Delays{2, 5, 1} : Delays{3, 6, 2}; }

} // namespace fb::adreno::ir3::cg
