// Intel Gen12 (Xe-LP, DG1) EU instructions: operands, native 128-bit encoder, flow control and SWSB scoreboard
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Field positions, opcode and type encodings follow Mesa 21.3.9 src/intel/compiler/brw_inst.h, brw_eu.cpp,
// brw_reg_type.c and brw_eu_emit.c for devinfo->ver == 12 (verx10 120); only align1 exists on Gen12.

#pragma once

#include "core/vec.h"
#include <stdint.h>

namespace fb::xe::eu {

// Gen12 hardware opcodes (brw_eu.cpp opcode_descs); kDo is a pseudo instruction that emits no code.
enum class Op : uint8_t {
    kIllegal = 0, kSync = 1,
    kJmpi = 32, kBrd = 33, kIf = 34, kBrc = 35, kElse = 36, kEndif = 37, kWhile = 39, kBreak = 40, kCont = 41,
    kHalt = 42, kCall = 44, kRet = 45, kGoto = 46,
    kSend = 49, kSendc = 50, kMath = 56,
    kAdd = 64, kMul = 65, kAvg = 66, kFrc = 67, kRndu = 68, kRndd = 69, kRnde = 70, kRndz = 71, kMac = 72,
    kMach = 73, kLzd = 74, kFbh = 75, kFbl = 76, kCbit = 77, kAddc = 78, kSubb = 79, kSad2 = 80, kSada2 = 81,
    kDp4a = 88, kMad = 91, kMadm = 93,
    kNop = 96, kMov = 97, kSel = 98, kMovi = 99, kNot = 100, kAnd = 101, kOr = 102, kXor = 103, kShr = 104,
    kShl = 105, kSmov = 106, kAsr = 108, kRor = 110, kRol = 111, kCmp = 112, kCmpn = 113, kCsel = 114,
    kBfrev = 119, kBfe = 120, kBfi1 = 121, kBfi2 = 122,
    kDo = 127,
};

enum class Type : uint8_t { kUB, kB, kUW, kW, kUD, kD, kHF, kF, kUV, kV, kVF };
enum class File : uint8_t { kArf = 0, kGrf = 1, kImm = 3 };

inline constexpr uint8_t kArfNull = 0x00, kArfAddr = 0x10, kArfAcc = 0x20, kArfFlag = 0x30, kArfMask = 0x40,
                         kArfState = 0x70, kArfControl = 0x80, kArfNotify = 0x90, kArfIp = 0xa0, kArfTdr = 0xb0,
                         kArfTimestamp = 0xc0;
inline constexpr uint32_t kGrfs = 128, kGrfBytes = 32;

// BRW_CONDITIONAL_*, BRW_PREDICATE_*, BRW_MATH_FUNCTION_*, TGL_SYNC_*, SFIDs (brw_eu_defines.h).
enum CondMod : uint8_t { kCmNone = 0, kCmZ = 1, kCmNz = 2, kCmG = 3, kCmGe = 4, kCmL = 5, kCmLe = 6, kCmO = 8, kCmU = 9 };
enum Pred : uint8_t { kPredNone = 0, kPredNormal = 1, kPredAnyV = 2, kPredAllV = 3, kPredAny8H = 8, kPredAll8H = 9,
                      kPredAny16H = 10, kPredAll16H = 11 };
enum MathFn : uint8_t { kMathInv = 1, kMathLog = 2, kMathExp = 3, kMathSqrt = 4, kMathRsq = 5, kMathSin = 6,
                        kMathCos = 7, kMathFdiv = 9, kMathPow = 10, kMathIdivQR = 11, kMathIdivQ = 12, kMathIdivR = 13 };
enum SyncFn : uint8_t { kSyncNop = 0, kSyncAllRd = 2, kSyncAllWr = 3 };
enum Sfid : uint8_t { kSfidNull = 0, kSfidSampler = 2, kSfidGateway = 3, kSfidSamplerCache = 4, kSfidRenderCache = 5,
                      kSfidUrb = 6, kSfidThreadSpawner = 7, kSfidConstCache = 9, kSfidDataCache = 10,
                      kSfidPixelInterp = 11, kSfidDataCache1 = 12 };

uint32_t type_size(Type t);
bool type_is_float(Type t);

// Operand: element regions are plain counts (<vstride;width,hstride>), subnr is a byte offset.
struct Reg {
    File file = File::kArf;
    Type type = Type::kUD;
    uint8_t nr = 0, subnr = 0;
    uint8_t vstride = 0, width = 1, hstride = 0;
    bool neg = false, abs = false;
    bool indirect = false;  // a0.addr_subnr + addr_imm (src0 only); may read [nr, nr + span bytes)
    uint8_t addr_subnr = 0;
    int16_t addr_imm = 0;
    uint16_t span = 0;
    uint32_t imm = 0;

    bool is_null() const { return file == File::kArf && nr == kArfNull; }
    bool is_grf() const { return file == File::kGrf; }
    bool is_imm() const { return file == File::kImm; }
};

Reg grf(uint32_t nr, Type t, uint32_t subnr = 0);         // <8;8,1>
Reg scalar(Reg r);                                         // <0;1,0>
Reg region(Reg r, uint32_t vstride, uint32_t width, uint32_t hstride);
Reg retype(Reg r, Type t);
Reg offset(Reg r, uint32_t bytes);                         // advance within / across GRFs
Reg neg(Reg r);
Reg abs(Reg r);
Reg null_reg(Type t = Type::kUD);
Reg arf(uint8_t nr, Type t, uint32_t subnr = 0);
Reg flag(uint32_t f);                                      // f0.0..f1.1 as UW
Reg acc(Type t);
Reg imm_f(float v);
Reg imm_d(int32_t v);
Reg imm_ud(uint32_t v);
Reg imm_w(int16_t v);
Reg imm_uw(uint16_t v);
Reg imm_v(uint32_t v);                                     // 8 x 4-bit signed
Reg imm_vf(uint32_t v);                                    // 4 x 8-bit restricted float

// SWSB annotation (tgl_swsb): RegDist plus one SBID token with SRC/DST/SET mode bits.
inline constexpr uint8_t kSbidSrc = 1, kSbidDst = 2, kSbidSet = 4;
struct Swsb {
    uint8_t regdist = 0, sbid = 0, mode = 0;
    bool operator==(const Swsb& o) const { return regdist == o.regdist && sbid == o.sbid && mode == o.mode; }
};
uint8_t swsb_encode(const Swsb& s);

struct Inst {
    Op op = Op::kNop;
    uint8_t exec = 8, group = 0;  // execution size and channel group (QtrCtrl / NibCtrl)
    Reg dst, src[3];
    uint8_t cmod = kCmNone;       // condition modifier; math function for kMath, sync function for kSync
    uint8_t pred = kPredNone, flag = 0;  // flag: f0.0 = 0, f0.1 = 1, f1.0 = 2, f1.1 = 3
    bool pred_inv = false, sat = false, nomask = false, acc_wr = false;
    // SEND / SENDC: src[0] payload (mlen GRFs), src[1] second payload (ex_mlen GRFs), immediate descriptors
    uint8_t sfid = 0;
    bool eot = false;
    uint32_t desc = 0, ex_desc = 0;
    // flow control targets in bytes relative to this instruction, filled by assemble()
    int32_t jip = 0, uip = 0;
    Swsb swsb;

    uint32_t mlen() const { return desc >> 25 & 0xf; }
    uint32_t rlen() const { return desc >> 20 & 0x1f; }
    uint32_t ex_mlen() const { return ex_desc >> 6 & 0x1f; }
};

inline constexpr uint32_t msg_desc(uint32_t mlen, uint32_t rlen, bool header) {
    return mlen << 25 | rlen << 20 | (header ? 1u << 19 : 0);
}
inline constexpr uint32_t msg_ex_desc(uint32_t ex_mlen) { return ex_mlen << 6; }

bool is_send(Op op);
bool is_3src(Op op);
bool is_flow(Op op);
bool is_unordered(const Inst& i);   // SBID tracked: sends and extended math

// One native 128-bit instruction as two little-endian qwords in host order; false if not encodable.
bool encode(const Inst& i, uint64_t out[2], const char** err);

// GRF ranges an instruction reads / writes (first register, count); false when the operand is not a GRF.
bool dst_grfs(const Inst& i, uint32_t& first, uint32_t& n);
bool src_grfs(const Inst& i, uint32_t s, uint32_t& first, uint32_t& n);

// Resolve structured flow control (IF/ELSE/ENDIF, DO/WHILE, BREAK/CONT) and encode the program.
// Output is little-endian 32-bit words ready to upload; nullptr on success, otherwise the reason.
const char* assemble(gpu::Vec<Inst>& prog, gpu::Vec<uint32_t>& out);

// Basic blocks and edges of a structured program as Mesa's cfg_t builds them (logical and physical edges);
// blocks are numbered in program order and block_of maps instructions to blocks.
struct CfgBlock {
    uint32_t start = 0, end = 0; // inclusive instruction range
};
struct CfgEdge {
    uint32_t from, to;
};
const char* build_cfg(const gpu::Vec<Inst>& prog, gpu::Vec<CfgBlock>& blocks, gpu::Vec<CfgEdge>& edges,
                      gpu::Vec<uint32_t>& block_of);

// Gen12 software scoreboard: assigns RegDist/SBID annotations and inserts SYNC.NOP where needed
// (port of Mesa brw_fs_scoreboard.cpp for the single in-order ALU pipe of verx10 120).
const char* lower_scoreboard(gpu::Vec<Inst>& prog);

} // namespace fb::xe::eu
