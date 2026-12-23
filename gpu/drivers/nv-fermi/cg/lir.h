// SM20 code generator internal representation: pre-encoded Fermi instructions with virtual register slots
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/vec.h"
#include "drivers/nv-common/cg_lir.h"
#include "drivers/nv-fermi/cg/sm20_cg.h"
#include "drivers/nv-fermi/sm20.h"

namespace fb::nvf::cg {

using gpu::Vec;
using nv_cg::kNoV;
using nv_cg::kSlots;
using nv_cg::VReg;
using nv_cg::Interval;
using nv_cg::Live;
using nv_cg::sort_idx;
using nv_cg::for_uses;
using nv_cg::for_defs;

inline constexpr uint8_t kSlotPos[kSlots] = {14, 20, 26, 49}; // 6-bit register fields of the 64-bit word

enum class Kind : uint8_t {
    kNormal,
    kLabel, // pseudo, no code; target = label id
    kBra,   // target = label
    kSsy,   // pushes reconvergence point target
    kPbk,   // pushes loop break target
    kPcnt,  // pushes loop continue target
    kSync,  // NOP.S; CFG successor = target (reconvergence label)
    kBrk,   // CFG successor = target (loop end)
    kCont,  // CFG successor = target (loop head)
    kExit,
};

struct Ref {
    uint32_t v = kNoV; // virtual register
    uint8_t sub = 0;   // component within a register tuple
};

struct LInst {
    Insn bits = 0;           // encoding with zero register fields for the slots in use
    Ref slot[kSlots];        // registers ORed into pos after allocation
    uint8_t pos[kSlots] = {kSlotPos[0], kSlotPos[1], kSlotPos[2], kSlotPos[3]}; // other fields: ATOM's result at 43
    uint8_t defs = 0;        // bit per slot that is written
    Kind kind = Kind::kNormal;
    bool early_clobber = false; // defs must not share registers with uses (texture ops)
    bool partial = false;       // writes only some lanes: the def also reads the old value
    uint32_t target = 0;        // label id
    uint32_t imp_off = 0, imp_n = 0; // implicit uses in Lir::imp (EXIT keeps FP outputs alive)
    [[nodiscard]] bool predicated() const { return ((bits >> 10) & 7) != 7; }
};

using Lir = nv_cg::LirBase<LInst, Insn, Kind>;

// Dense bit set
class Bits {
public:
    bool init(size_t n) {
        n_ = n;
        if (!w_.resize((n + 31) / 32)) return false;
        for (uint32_t& x : w_) x = 0;
        return true;
    }
    void set(size_t i) { w_[i / 32] |= 1u << (i % 32); }
    void clr(size_t i) { w_[i / 32] &= ~(1u << (i % 32)); }
    [[nodiscard]] bool get(size_t i) const { return (w_[i / 32] >> (i % 32)) & 1; }
    [[nodiscard]] size_t words() const { return w_.size(); }
    uint32_t* data() { return w_.data(); }
    const uint32_t* data() const { return w_.data(); }

private:
    Vec<uint32_t> w_;
    size_t n_ = 0;
};

// Attribute usage for the program header, indexed by a[] word (address / 4)
inline constexpr unsigned kAttrWords = 0x100;
struct SphDesc {
    gpu::shader::Stage stage = gpu::shader::Stage::kVertex;
    Vec<uint8_t> in;  // VP: 1 = read; FP: interpolation mode (1 flat, 2 perspective, 3 linear)
    Vec<uint8_t> out; // VP: 1 = written
    uint8_t color_rts = 0;        // FP
    bool depth = false, kills = false, broadcast = false;
    bool mem_access = false, stores = false; // global memory loads or stores / stores and atomics
    uint32_t local_bytes = 0;
    uint8_t gs_prim = 0, gs_invocations = 1; // GP: OUTPUT_PRIM 1 points, 6 line strip, 7 triangle strip
    uint16_t gs_vertices = 1;
};

// isel.cc: IR to LIR, fills the program info and header description
const char* select(const gpu::shader::Module& m, const Sm20Options& o, Lir& L, Sm20Program& p, SphDesc& sph);
// ra.cc: liveness based linear scan allocation with spilling; returns per vreg registers in phys
const char* allocate(Lir& L, uint32_t max_gprs, Vec<uint8_t>& phys, uint32_t& gprs, uint32_t& spills);
// emit.cc: final instruction words and the 20 word program header
const char* encode(const Lir& L, const Vec<uint8_t>& phys, Vec<uint32_t>& out, uint32_t& insns);
void build_sph(const SphDesc& d, uint32_t (&h)[kSphWords]);
// Selection, allocation and the program header (appended to p.code), shared by the SM20 and Kepler encoders
const char* lower(const gpu::shader::Module& m, const Sm20Options& o, Lir& L, Vec<uint8_t>& phys, Sm20Program& p);
// Instruction word with the allocated registers; kBadInsn when one is out of range
Insn with_regs(const LInst& in, const Vec<uint8_t>& phys);
[[nodiscard]] constexpr bool has_target(Kind k) { return k == Kind::kBra || k == Kind::kSsy || k == Kind::kPbk || k == Kind::kPcnt; }
// Relative branch target in bytes from the next instruction (emitFlow)
[[nodiscard]] constexpr Insn with_rel(Insn w, int32_t rel) {
    return (w & ~(Insn{0xffffff} << 26)) | Insn{uint32_t(rel) & 0xffffffu} << 26;
}

} // namespace fb::nvf::cg
