// Adreno a6xx/a7xx ir3 shader instruction encoder, decoder and disassembler
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

// Bit layouts follow the reverse-engineered ISA description in Mesa (src/freedreno/isa/ir3*.xml),
// the disassembly uses the same syntax.
#pragma once

#include "core/vec.h"
#include <stddef.h>
#include <stdint.h>

namespace fb::adreno::ir3 {

// Shader ISA generation: a6xx (600..699) or a7xx (a730/a740/a750/X1-85).
enum class Gen : uint16_t { kA6xx = 600, kA7xx = 700 };

enum class Op : uint8_t {
    // cat0: flow control
    kNop, kEnd, kRet, kEmit, kCut, kChmask, kChsh, kFlowRev, kShpe, kPredt, kPredf, kPrede,
    kKill, kJump, kCall, kBkt, kGetone, kShps, kGetlast,
    kBr, kBrao, kBraa, kBrac, kBany, kBall,
    // cat1: moves (mov covers cov, mova and mova1)
    kMov, kMovs, kSwz, kGat, kSct, kMovmsk,
    // cat2: one and two source ALU
    kAddF, kMinF, kMaxF, kMulF, kSignF, kCmpsF, kAbsnegF, kCmpvF,
    kFloorF, kCeilF, kRndneF, kRndazF, kTruncF,
    kAddU, kAddS, kSubU, kSubS, kCmpsU, kCmpsS, kMinU, kMinS, kMaxU, kMaxS, kAbsnegS,
    kAndB, kOrB, kNotB, kXorB, kCmpvU, kCmpvS, kMulFMul2, kAddFMul2, kMulFDiv2, kAddFDiv2,
    kMulU24, kMulS24, kMullU, kBfrevB, kClzS, kClzB, kShlB, kShrB, kAshrB, kBaryF, kFlatB,
    kMgenB, kGetbitB, kSetrm, kCbitsB, kShb, kMsad,
    // cat3: three source ALU
    kMadU16, kMadshU16, kMadS16, kMadshM16, kMadU24, kMadS24, kMadF16, kMadF32,
    kSelB16, kSelB32, kSelS16, kSelS32, kSelF16, kSelF32, kSadS16, kSadS32,
    kMadF16Mul2, kMadF32Mul2, kMadF16Div2, kMadF32Div2,
    kShrm, kShlm, kShrg, kShlg, kAndg, kDp2acc, kDp4acc, kWmm, kWmmAccu,
    // cat4: special functions
    kRcp, kRsq, kLog2, kExp2, kSin, kCos, kSqrt, kHrsq, kHlog2, kHexp2,
    // cat5: texture and subgroup
    kIsam, kIsaml, kIsamm, kSam, kSamb, kSaml, kSamgq, kGetlod, kConv, kConvm,
    kGetsize, kGetbuf, kGetpos, kGetinfo, kDsx, kDsy,
    kGather4r, kGather4g, kGather4b, kGather4a, kSamgp0, kSamgp1, kSamgp2, kSamgp3,
    kDsxpp1, kDsypp1, kRgetpos, kRgetinfo, kTcinv, kImgHof, kImgPcmn, kImgBindless,
    kBrcstActive, kQuadBrcst, kQuadHoriz, kQuadVert, kQuadDiag,
    // cat6: memory (ldg/stg with src[1] set are the .a register offset forms)
    kLdg, kLdgK, kStg, kLdl, kLdp, kLdlw, kStl, kStp, kStlw, kLdlv, kStc, kStsc,
    kLdc, kLdcK, kGetspid, kGetwid, kGetfiberid, kResinfoB, kResbase, kLdibB, kStibB,
    kAtomicL, kAtomicG, kAtomicB, kShfl, kRayIntersection,
    // cat7: barriers, caches, alias table
    kBar, kFence, kSleep, kIcinv, kDccln, kDcinv, kDcflu, kCcinv, kLock, kUnlock, kAlias,
    kCount
};

// Data type field; in cat6 atomics kU8 (6) reads as u64 and in cat1 7 is a half type.
enum class Type : uint8_t { kF16, kF32, kU16, kU32, kS16, kS32, kU8, kU8_32 };
enum class Cond : uint8_t { kLt, kLe, kGt, kGe, kEq, kNe };
enum class AtomicOp : uint8_t { kAdd, kSub, kXchg, kInc, kDec, kCmpxchg, kMin, kMax, kAnd, kOr, kXor };

enum class Kind : uint8_t { kNone, kGpr, kConst, kImm, kFlut, kRelGpr, kRelConst };

struct Reg {
    Kind kind = Kind::kNone;
    bool half = false;
    bool neg = false;  // (neg); (not) on bitwise ops; ! on cat0 predicates
    bool abs = false;
    bool r = false;    // (r): repeat steps this source; .u on mova
    bool last = false; // (last): last use of the GPR
    uint16_t num = 0;  // kGpr/kConst: index * 4 + component
    int32_t val = 0;   // kImm value (floats as bits), kFlut table index, kRel* offset
};

// GPR numbers 61 and 62 are the address and predicate registers; r48-r55 are shared.
constexpr uint16_t kRegA0 = 61u * 4u, kRegP0 = 62u * 4u;

constexpr Reg gpr(uint16_t n, uint8_t c = 0) { return {Kind::kGpr, false, false, false, false, false, static_cast<uint16_t>(n * 4u + c), 0}; }
constexpr Reg hgpr(uint16_t n, uint8_t c = 0) { return {Kind::kGpr, true, false, false, false, false, static_cast<uint16_t>(n * 4u + c), 0}; }
constexpr Reg cnst(uint16_t n, uint8_t c = 0, bool half = false) { return {Kind::kConst, half, false, false, false, false, static_cast<uint16_t>(n * 4u + c), 0}; }
constexpr Reg imm(int32_t v, bool half = false) { return {Kind::kImm, half, false, false, false, false, 0, v}; }
constexpr Reg immf(float f) { return imm(__builtin_bit_cast(int32_t, f)); }
constexpr Reg flut(int32_t index, bool half = false) { return {Kind::kFlut, half, false, false, false, false, 0, index}; }
constexpr Reg rel_gpr(int32_t off, bool half = false) { return {Kind::kRelGpr, half, false, false, false, false, 0, off}; }
constexpr Reg rel_const(int32_t off, bool half = false) { return {Kind::kRelConst, half, false, false, false, false, 0, off}; }
constexpr Reg a0x() { return {Kind::kGpr, false, false, false, false, false, kRegA0, 0}; }
constexpr Reg p0(uint8_t c = 0, bool inv = false) { return {Kind::kGpr, false, inv, false, false, false, static_cast<uint16_t>(kRegP0 + c), 0}; }

// One instruction; unused fields stay at their defaults. Operand slots follow the disassembly
// order (stg/stl/stp/stlw: src[0] address, value last); test/ir3_isa_test.cc has every form.
struct Instr {
    Op op = Op::kNop;
    bool sy = false, ss = false, jp = false, ul = false, sat = false, eq = false, ei = false;
    uint8_t repeat = 0;     // (rptN)
    uint8_t nop = 0;        // (nopN) on cat2/cat3, needs repeat == 0 and no (r) on src1/src2
    Reg dst[4];             // dst[1..3] only for swz/sct
    Reg src[4];             // cat5: coordinate, second source (isam: imm offset), s2en register
    Reg res;                // cat6 UAV/UBO index: kImm or kGpr
    Type type = Type::kU32; // cat1 destination, cat5 result, cat6 data type
    Type src_type = Type::kU32;
    Cond cond = Cond::kLt;
    AtomicOp aop = AtomicOp::kAdd;
    int32_t imm = 0;        // cat0 immediate/branch offset; cat6 address offset
    uint32_t size = 0;      // cat6 element count / load size; cat5 brcst cluster code; cat0 getlast code
    uint8_t index = 0;      // brac index; shfl mode; alias table size minus one
    uint8_t round = 0;      // cat1 rounding mode
    // cat0 end-of-memory hints
    bool eolm = false, eogm = false, eostsc = false;
    // cat3 dp2acc/dp4acc
    bool mixed = false, high = false;
    // cat5
    uint8_t wrmask = 0, samp = 0, tex = 0, desc_mode = 0, base = 0;
    bool is3d = false, a = false, o = false, p = false, sv = false, clp = false, one_d = false;
    bool desc = false;      // s2en/bindless encoding (bit 51)
    bool ssd = false;       // img_bindless match mode
    // cat6
    uint8_t dim = 1, comps = 1, mode = 0, shift = 0;
    bool typed = false, bindless = false, rck = false, u = false, has_off = false;
    uint16_t cdst = 0;      // const file destination offset
    bool cdst_a1 = false;   // ... added to a1.x
    // cat7
    bool g = false, l = false, rd = false, wr = false, all = false, sleep_long = false;
    uint8_t scope = 0;      // alias: 0 tex, 1 rt, 2/3 mem
    bool alias_b = false;   // alias source type: false float, true bits
};

enum class Status : uint8_t {
    kOk,       // canonical encoding
    kReserved, // decoded; bits the ISA leaves open differ from the canonical encoding
    kInvalid,  // unknown opcode, invalid field or fixed bits that differ, for this generation
};

// Encodes into w[0] (bits 0..31, first in memory) and w[1]. Values are native integers:
// convert with cpu_to_le32 when writing them to GPU memory. Returns false and sets *err
// for unknown opcodes, values out of range and operand forms the opcode cannot take.
bool encode(const Instr& in, Gen gen, uint32_t w[2], const char** err = nullptr);
Status decode(const uint32_t w[2], Gen gen, Instr& out);
// Appends the disassembly of one instruction without newline; false if unprintable.
bool disasm(const Instr& in, Gen gen, gpu::Vec<char>& out);
// Disassembles n instructions (2n words), one line each; undecodable words print raw.
void disasm_words(const uint32_t* w, size_t n, Gen gen, gpu::Vec<char>& out);
const char* op_name(Op op);

// Collects encoded instructions; the first error stops further emission.
class Emitter {
public:
    explicit Emitter(Gen gen) : gen_(gen) {}
    bool emit(const Instr& in);
    const gpu::Vec<uint32_t>& words() const { return words_; }
    size_t count() const { return words_.size() / 2u; }
    const char* error() const { return err_; }

private:
    Gen gen_;
    gpu::Vec<uint32_t> words_;
    const char* err_ = nullptr;
};

} // namespace fb::adreno::ir3
