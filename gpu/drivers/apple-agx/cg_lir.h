// Apple AGX shader compiler internals: scalar low-level IR between selection and register allocation
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

#include "core/vec.h"
#include "drivers/apple-agx/compiler.h"
#include "drivers/apple-agx/isa.h"

namespace fb::apple_agx::cg {

inline constexpr uint32_t kNoV = ~0u;

// Operand: 32-bit virtual register (kV, kV16 its low half), uniform word, 8-bit immediate or a preloaded register
struct Opd {
    enum class K : uint8_t { kNone, kV, kV16, kU, kImm, kPhys } k = K::kNone;
    uint32_t v = 0;
    bool abs = false, neg = false, sx = false;
};
inline Opd ov(uint32_t v) { return {Opd::K::kV, v}; }
inline Opd ov16(uint32_t v) { return {Opd::K::kV16, v}; }
inline Opd ou(uint32_t u) { return {Opd::K::kU, u}; }
inline Opd oimm(uint32_t i) { return {Opd::K::kImm, i & 0xffu}; }
inline Opd ophys(uint32_t r) { return {Opd::K::kPhys, r}; }

enum class LOp : uint8_t {
    kMov, kMovImm, kFAdd, kFMul, kFMa, kFUn, kIAdd, kIMad, kBitop, kBfi, kBfeil, kAsr, kConv, kICmpSel, kFCmpSel,
    kGetSr,
    kLoad,    // device_load: d group, s0 = uniform address pair (kU) , s1 = offset (kV or kImm with imm16 in aux3)
    kWait,
    kIter,    // d group of count, aux cf, aux2 persp
    kLdcf,    // d group of 3 * count, aux cf
    kStVar,   // s0, aux index
    kStore,   // s0 base (kU pair or 64-bit group), s1 32-bit word index, s2 value, aux fmt, aux2 mask
    kAtomic,  // d old value or kNoV, s0 base as kStore, s1 word index, s2 data group (cmpxchg: new, comparand), aux op
    kBarrier, // aux 0 threadgroup_barrier, else memory_barrier a << 8 | b << 4 | c
    kImgStore, // s0 data group of 4, s1 coordinate group, aux dim, aux2 image unit
    kLocalLoad,   // d, s0 16-bit byte address (kV16) of threadgroup memory
    kLocalStore,  // s0 address as kLocalLoad, s1 value
    kLocalAtomic, // d old value or kNoV, s0 address as kLocalLoad, s1 data group as kAtomic, aux op
    kTex,     // d group, s0 coords group, s1 lod (kV16) or gradient group, s2 compare ref and offset group;
              // aux dim | mask << 4 | load << 8 | LOD mode << 12 | compare << 16 | offset << 17 | gather << 18 | lodq << 21
              // | image << 22 (aux2 the image unit, sampler 0) | coherent << 23
    kStTile,  // s0 group, aux fmt, aux2 mask, aux3 offset, s1 sample mask (kImm, kNone all samples)
    kLdTile,  // d group, aux fmt, aux2 mask, aux3 offset, s1 sample mask (kImm, kNone all samples)
    kSpill,   // stack_store s0 at byte offset aux
    kFill,    // stack_load d from byte offset aux (wait slot 0)
    kZs,      // s0
    kDiscard, // sample_mask 0xff, 0
    kSampleMask, // sample_mask s0, s1 (kImm or kV16)
    kWaitPix, // aux i, aux2 j
    kR0l,     // mov r0l, aux
    kIf,      // if_icmp nueq s0, 0, 1
    kElse,    // else_icmp ueq 0, 0, 1
    kEndIf,   // pop_exec 1
    kLoop,    // push_exec 2, loop header follows
    kEndLoop, // while_icmp ueq 0, 0, 2; jmp_exec_any header; pop_exec 2
    kPop,     // pop_exec aux
    kBreak,   // control flow edge only: to the end of the loop
    kCont,    // control flow edge only: to the loop's latch
    kExit,    // control flow edge only: to the end of the program (kill, return)
    kStop,
};

struct LInst {
    LOp op = LOp::kMov;
    uint32_t d = kNoV; // first register of the destination group
    bool d16 = false;  // destination is the low half of d
    bool d64 = false;  // 64-bit destination pair d, d + 1
    bool sat = false;
    Opd s[4];
    uint32_t aux = 0, aux2 = 0, aux3 = 0;
};

// Registers of a group are consecutive; group of a register is kNoV for single ones
struct VReg {
    uint32_t group = kNoV, gidx = 0;
};
struct Group {
    uint32_t first = 0, n = 0;
};

struct Lir {
    gpu::Vec<LInst> code;
    gpu::Vec<VReg> vregs;
    gpu::Vec<Group> groups;
    uint32_t fixed_until = 0; // instructions before this index read the preloaded vertex shader registers
    uint32_t end_at = 0;      // first instruction of the output stores, where kExit leads
    bool any_cf = false;      // r0l is used
    uint32_t spill_bytes = 0; // stack bytes of spilled registers
    uint32_t new_vreg() {
        (void)vregs.push(VReg{});
        return static_cast<uint32_t>(vregs.size() - 1);
    }
    uint32_t new_group(uint32_t n) {
        const uint32_t first = static_cast<uint32_t>(vregs.size()), g = static_cast<uint32_t>(groups.size());
        for (uint32_t i = 0; i < n; ++i) (void)vregs.push(VReg{g, i});
        (void)groups.push(Group{first, n});
        return first;
    }
};

// Liveness, allocation within the 128 registers (r0 reserved for the mask stack) and encoding
bool allocate_and_emit(Lir& lir, Program& out);

} // namespace fb::apple_agx::cg
