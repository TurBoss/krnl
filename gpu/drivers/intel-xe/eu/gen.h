// Intel EU hardware generations: instruction field layouts, opcode numbers, type codes and limits as data
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// The encoder and decoder are generic over this table; a generation differs only in its rows. Facts come from
// Mesa src/intel/compiler/gen (pre_xe.json, xe.json, gen_opcodes.py) and compiler/elk (elk_inst.h, elk_eu.c).

#pragma once

#include "eu.h"

namespace fb::xe::eu {

// Operand fields of the 1 and 2 source forms, relative to F::kDst / kSrc0 / kSrc1.
enum OperandField : uint8_t {
    kOfFile, kOfType, kOfNr, kOfSub, kOfAddrMode, kOfAddrSub, kOfAddrImm, kOfAbs, kOfNeg, kOfHstride, kOfWidth,
    kOfVstride, kOfSwizzle, kOfIsImm, kOfSub16, kOfAddrImm16, kOperandFields,
};
// Source fields of the 3 source forms, relative to F::kT0 / kT1 / kT2.
enum TernaryField : uint8_t {
    kTfFile, kTfType, kTfNr, kTfSub, kTfAbs, kTfNeg, kTfHstride, kTfVstride, kTfIsImm, kTfImm, kTfSwizzle, kTfRep,
    kTfSub16, kTfHalf, kTfArf, kTernaryFields,
};

enum class F : uint8_t {
    kOpcode, kSwsb, kExec, kGroup, kFlagSub, kFlagNr, kPred, kPredInv, kDebug, kNoMask, kAtomic, kAccWr, kBranchCtrl,
    kFusion, kSat, kCmod, kMathFn, kSyncFn, kDdClear, kDdCheck, kThreadCtrl, kAlign16, kMaskEx,
    kImm, kImm64Lo, kImm64Hi, kJip, kUip, kJump, kPop,
    kDst, kDstEnd = kDst + kOperandFields - 1, kDstMask,
    kSrc0, kSrc0End = kSrc0 + kOperandFields - 1,
    kSrc1, kSrc1End = kSrc1 + kOperandFields - 1,
    kTExec, kTDstFile, kTDstMrf, kTDstArf, kTDstType, kTDstNr, kTDstSub, kTDstHstride, kTDstMask, kTDstSub16, kTSrcType, kTFlagSub, kTFlagNr,
    kT0, kT0End = kT0 + kTernaryFields - 1,
    kT1, kT1End = kT1 + kTernaryFields - 1,
    kT2, kT2End = kT2 + kTernaryFields - 1,
    kBfnCmod, kBfnFn, kDpasRcount, kDpasSdepth, kDpasSub1, kDpasSub2,
    kSfid, kEot, kDesc, kExDesc, kDescReg, kExDescReg, kExDescSub, kExBso, kSrc1Len, kExDescExtra, kBaseMrf,
    kSsDstFile, kSsDstType, kSsDstNr, kSsDstSub, kSsSrc0Nr, kSsSrc0Sub, kSsSrc1File, kSsSrc1Nr,
    kSsFlagSub, kSsFlagNr, kSsNoMask, kSsExDesc,
    kCount,
};
constexpr F operator+(F f, uint8_t o) { return static_cast<F>(static_cast<uint8_t>(f) + o); }

struct BitRange {
    uint8_t hi, lo;
};
// A field stored in up to five pieces, most significant first; the low `shift` value bits are not stored.
struct FieldBits {
    uint8_t n = 0, shift = 0;
    BitRange r[5] = {};
};
struct Layout {
    FieldBits f[static_cast<size_t>(F::kCount)];
};

enum class Fmt : uint8_t { kNone, kPlain, kOne, kTwo, kThree, kDpas, kSend, kSplitSend, kBranch1, kBranch2 };
struct OpTable {
    uint8_t hw[256];    // Op -> opcode bits, 0xff when the generation lacks it
    Fmt fmt[256];
    uint8_t op_of[128]; // opcode bits -> Op, kIllegal when unassigned
};

struct TypeCodes {
    int8_t reg[kTypes], imm[kTypes], three[kTypes]; // -1: not encodable
    int8_t three_int[8], three_float[8];            // code -> Type of the 3 source forms
};

enum class SwsbModel : uint8_t { kNone, kGfx12, kGfx125, kXe2 };
enum class FlowModel : uint8_t { kGfx4, kGfx6, kGfx7, kGfx8, kXe }; // branch operands and target fields

struct Gen {
    const char* name;
    uint16_t verx10;
    uint8_t grf_bytes, grf_shift;
    uint16_t grfs, large_grfs; // per thread; large_grfs 0 without a large register file mode
    uint8_t mrfs;              // message registers (before Gfx7)
    uint8_t group_unit;        // channel group granularity
    uint8_t jump_unit;         // bytes per branch offset unit
    uint8_t jmpi_unit;         // same for JMPI, CALL and CALLA
    uint8_t vxh_code;          // vertical stride code of register indirect regions
    uint8_t sbids;
    SwsbModel swsb;
    FlowModel flow;
    const Layout* layout;
    const OpTable* ops;
    const TypeCodes* types;
    uint32_t type_mask;        // operand types the execution units implement
    bool align16, align1_3src;
    bool has_lsc, has_dword_mul, has_systolic;
    bool df_math;              // Xe-LPG: 64-bit float runs out of order in the math pipe (Mesa has_64bit_float_via_math_pipe)
    bool vec4_dispatch;        // vertex and geometry threads hold two vertices or primitives of four channels each (before Gfx8)
    bool split_send;           // messages take a second payload
    uint8_t scratch_bti;       // surface index of the scratch space
    bool scratch_surface;      // it is a buffer in the binding table, at g0.5 of the thread
    bool scratch_lsc;          // Gfx12.5: LSC messages through the SURFTYPE_SCRATCH state at g0.5, extended descriptor in a0

    bool has(Op op) const { return ops->hw[static_cast<uint8_t>(op)] != 0xff; }
    bool has(Type t) const { return type_mask >> static_cast<uint32_t>(t) & 1; }
    Fmt fmt(Op op) const { return ops->fmt[static_cast<uint8_t>(op)]; }
    const FieldBits& bits(F f) const { return layout->f[static_cast<size_t>(f)]; }
};

const Gen* gen_for(uint32_t verx10); // nullptr when the generation is not described
const Gen* gen_for_ip(uint32_t ip);  // by graphics IP version x100 (GMD_ID); tells Xe-LPG from Gfx12.5
const Gen* gen_at(uint32_t index);   // enumeration for tests; nullptr past the end

const char* op_name(Op op);

} // namespace fb::xe::eu
