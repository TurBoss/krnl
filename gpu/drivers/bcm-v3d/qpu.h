// Broadcom V3D 4.2 / 7.1 QPU instruction encoder, decoder and disassembler
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "abi/endian.h"

// Broadcom published no ISA manual for V3D 4.x/7.x. The encoding was worked out from Mesa
// src/broadcom/qpu (qpu_pack.c, qpu_instr.c) and the compiler that uses it. ver is 42 or 71.
namespace fb::v3d::qpu {

inline constexpr uint32_t kVer42 = 42, kVer71 = 71;

enum class AddOp : uint8_t {
    kFadd, kFaddnf, kVfpack, kAdd, kSub, kFsub, kMin, kMax, kUmin, kUmax, kShl, kShr, kAsr, kRor,
    kFmin, kFmax, kVfmin, kAnd, kOr, kXor, kVadd, kVsub, kNot, kNeg, kFlapush, kFlbpush, kFlpop,
    kRecip, kSetmsf, kSetrevf, kNop, kTidx, kEidx, kLr, kVfla, kVflna, kVflb, kVflnb, kFxcd, kXcd,
    kFycd, kYcd, kMsf, kRevf, kIid, kSampid, kBarrierid, kTmuwt, kVpmsetup, kVpmwt, kFlafirst,
    kFlnafirst, kLdvpmvIn, kLdvpmvOut, kLdvpmdIn, kLdvpmdOut, kLdvpmp, kRsqrt, kExp, kLog, kSin,
    kRsqrt2, kLdvpmgIn, kLdvpmgOut, kFcmp, kVfmax, kFround, kFtoin, kFtrunc, kFtoiz, kFfloor,
    kFtouz, kFceil, kFtoc, kFdx, kFdy, kStvpmv, kStvpmd, kStvpmp, kItof, kClz, kUtof,
    // V3D 7.1 only
    kVfadd, kVfsub, kVfcmp, kVfmov, kVfabs, kVfneg, kVfnab, kFmov, kMov, kVpack, kV8pack, kV10pack,
    kV11fpack, kBallot, kBcastf, kAlleq, kAllfeq, kRotq, kRot, kShuffle, kSetnnmodeUU,
    kSetnnmodeSU, kSetnnmodeUS, kSetnnmodeSS,
    kCount
};

enum class MulOp : uint8_t {
    kAdd, kSub, kUmul24, kVfmul, kSmul24, kMultop, kFmov, kMov, kNop, kFmul,
    // V3D 7.1 only
    kV8dot, kFtounorm16, kFtosnorm16, kVftounorm8, kVftosnorm8, kFunpackunormlo, kFunpackunormhi,
    kFunpacksnormlo, kFunpacksnormhi, kVftounorm10lo, kVftounorm10hi,
    kCount
};

// Input modifiers: f32 ops take kAbs..kMax0 (kSat..kMax0 only in 7.1 fmov), 2x16 ops kFF..kSwap,
// 7.1 mov kUL..kIH
enum class Unpack : uint8_t {
    kNone, kAbs, kL, kH, kSat, kNsat, kMax0, kFF, kLL, kHH, kSwap, kUL, kUH, kIL, kIH
};
enum class Pack : uint8_t { kNone, kL, kH };  // f32 result to the low or high f16 half

enum class Cond : uint8_t { kNone, kIfA, kIfB, kIfNA, kIfNB };
enum class PushFlag : uint8_t { kNone, kPushZ, kPushN, kPushC };
// Values are the hardware codes 4..15
enum class UpdateFlag : uint8_t {
    kNone = 0, kAndZ = 4, kAndNZ, kNorNZ, kNorZ, kAndN, kAndNN, kNorNN, kNorN, kAndC, kAndNC,
    kNorNC, kNorC
};

// V3D 4.2 ALU input mux
enum class Mux : uint8_t { kR0, kR1, kR2, kR3, kR4, kR5, kA, kB };

// Magic write addresses (with magic set); reserved ones per version see magic_waddr_valid()
namespace waddr {
inline constexpr uint8_t kR0 = 0, kR1 = 1, kR2 = 2, kR3 = 3, kR4 = 4, kR5 = 5, kQuad = 5, kNop = 6,
    kTlb = 7, kTlbu = 8, kUnifa = 9, kTmul = 10, kTmud = 11, kTmua = 12, kTmuau = 13, kVpm = 14,
    kVpmu = 15, kSync = 16, kSyncu = 17, kSyncb = 18, kRecip = 19, kRsqrt = 20, kExp = 21,
    kLog = 22, kSin = 23, kRsqrt2 = 24, kTmuc = 32, kTmus = 33, kTmut = 34, kTmur = 35,
    kTmui = 36, kTmub = 37, kTmudref = 38, kTmuoff = 39, kTmuscm = 40, kTmusf = 41,
    kTmuslod = 42, kTmuhs = 43, kTmuhscm = 44, kTmuhsf = 45, kTmuhslod = 46, kR5rep = 55,
    kRep = 55;
} // namespace waddr

// Signal bits; only the combinations of the per-version signal field are encodable
namespace sig {
inline constexpr uint32_t kThrsw = 1u << 0, kLdunif = 1u << 1, kLdunifa = 1u << 2,
    kLdunifrf = 1u << 3, kLdunifarf = 1u << 4, kLdtmu = 1u << 5, kLdvary = 1u << 6,
    kLdtlb = 1u << 7, kLdtlbu = 1u << 8, kUcb = 1u << 9, kRotate = 1u << 10, kWrtmuc = 1u << 11,
    kSmimmA = 1u << 12, kSmimmB = 1u << 13, kSmimmC = 1u << 14, kSmimmD = 1u << 15;
// Signals that write sig_addr (they take the condition field)
inline constexpr uint32_t kWritesAddr = kLdunifrf | kLdunifarf | kLdvary | kLdtmu | kLdtlb | kLdtlbu;
inline constexpr uint32_t kSmimm = kSmimmA | kSmimmB | kSmimmC | kSmimmD;
} // namespace sig

enum class BranchCond : uint8_t { kAlways, kA0, kNa0, kAllA, kAnyNa, kAnyA, kAllNa };
enum class Msfign : uint8_t { kNone, kP, kQ };
enum class BranchDest : uint8_t { kAbs, kRel, kLinkReg, kRegfile };

// 4.2 uses mux (and Instr::raddr_a/raddr_b), 7.1 raddr: register file or small immediate index
struct Input {
    Mux mux = Mux::kR0;
    uint8_t raddr = 0;
    Unpack unpack = Unpack::kNone;
};

template <class Op> struct Alu {
    Op op = Op::kNop;
    Input a, b;
    uint8_t waddr = waddr::kNop;
    bool magic = true;
    Pack pack = Pack::kNone;
    Cond cond = Cond::kNone;
    PushFlag pf = PushFlag::kNone;
    UpdateFlag uf = UpdateFlag::kNone;
};

// offset in bytes: kRel relative to the instruction after the three delay slots, kAbs absolute
struct Branch {
    BranchCond cond = BranchCond::kAlways;
    Msfign msfign = Msfign::kNone;
    BranchDest bdi = BranchDest::kRel, bdu = BranchDest::kRel;
    bool ub = false;
    uint8_t raddr_a = 0;
    int32_t offset = 0;
};

// A default constructed Instr is the nop of both versions
struct Instr {
    bool is_branch = false;
    uint32_t sig = 0;
    uint8_t sig_addr = 0;
    bool sig_magic = false;
    uint8_t raddr_a = 0, raddr_b = 0;  // 4.2 register file ports; raddr_b is the index with kSmimmB
    Alu<AddOp> add;
    Alu<MulOp> mul;
    Branch br;
};

// Operand helpers for a backend: set the op first, then its sources
enum class Operand : uint8_t { kAddA, kAddB, kMulA, kMulB };
struct Src {
    enum class Kind : uint8_t { kRf, kAcc, kImm } kind;
    uint8_t index;  // register, accumulator r0..r5 (4.2) or small immediate index
};
[[nodiscard]] constexpr Src rf(uint8_t n) { return {Src::Kind::kRf, n}; }
[[nodiscard]] constexpr Src acc(uint8_t n) { return {Src::Kind::kAcc, n}; }
[[nodiscard]] constexpr Src imm(uint8_t index) { return {Src::Kind::kImm, index}; }

// Places a source: 4.2 shares the two raddr ports and puts small immediates on raddr_b,
// 7.1 has one raddr per operand and one small immediate per instruction
[[nodiscard]] bool set_src(uint32_t ver, Instr& in, Operand which, Src s);
[[nodiscard]] bool small_imm_index(uint32_t value, uint8_t& index);
[[nodiscard]] uint32_t small_imm_value(uint8_t index);

[[nodiscard]] int num_src(AddOp op);
[[nodiscard]] int num_src(MulOp op);
[[nodiscard]] bool has_dst(AddOp op);
[[nodiscard]] bool has_dst(MulOp op);
[[nodiscard]] bool magic_waddr_valid(uint32_t ver, uint8_t w);
[[nodiscard]] const char* name(AddOp op);
[[nodiscard]] const char* name(MulOp op);

// Semantic checks beyond encodability (reserved magic waddrs, unused small immediates);
// returns nullptr when fine. encode() runs it as well.
[[nodiscard]] const char* check(uint32_t ver, const Instr& in);

// Rejects what the hardware cannot express; err gets the reason
[[nodiscard]] bool encode(uint32_t ver, const Instr& in, uint64_t& word, const char** err = nullptr);
[[nodiscard]] bool decode(uint32_t ver, uint64_t word, Instr& out);

// Text in Mesa's QPU assembly syntax; returns the full length like snprintf
size_t disasm(uint32_t ver, const Instr& in, char* out, size_t cap);
size_t disasm(uint32_t ver, uint64_t word, char* out, size_t cap);

// Instructions are 64-bit little-endian words in GPU memory
inline void store(uint64_t* dst, uint64_t word) { *dst = abi::cpu_to_le64(word); }
[[nodiscard]] inline uint64_t load(const uint64_t* src) { return abi::le64_to_cpu(*src); }

} // namespace fb::v3d::qpu
