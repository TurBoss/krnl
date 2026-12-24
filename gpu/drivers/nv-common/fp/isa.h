// NV30 / NV40 fragment program instruction encoding (GeForce FX, GeForce 6/7, RSX)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

// Fields: nouveau nvfx_shader.h:150-375 and its emitter nvfx_fragprog.c:85-370, RPCS3 RSXFragmentProgram.h:30-160
// (OPDEST, SRC0-2) and Assembler/FPToCFG.cpp:160-250 (inline constants, IFE / LOOP / REP offsets). Word 0 holds the
// opcode and destination, words 1-3 sources 0-2; an instruction with a constant source is followed by its constant.
namespace fb::nv::fp::isa {

enum Op : uint8_t {
    kNop = 0x00, kMov = 0x01, kMul = 0x02, kAdd = 0x03, kMad = 0x04, kDp3 = 0x05, kDp4 = 0x06, kDst = 0x07, kMin = 0x08,
    kMax = 0x09, kSlt = 0x0a, kSge = 0x0b, kSle = 0x0c, kSgt = 0x0d, kSne = 0x0e, kSeq = 0x0f, kFrc = 0x10, kFlr = 0x11,
    kKil = 0x12, kDdx = 0x15, kDdy = 0x16, kTex = 0x17, kTxp = 0x18, kTxd = 0x19, kRcp = 0x1a, kRsqNv30 = 0x1b,
    kEx2 = 0x1c, kLg2 = 0x1d, kStr = 0x20, kSfl = 0x21, kCos = 0x22, kSin = 0x23, kTxlNv40 = 0x2f, kTxb = 0x31,
    // NV4x flow control: opcode bit 6 is bit 31 of word 2
    kBrk = 0x40, kCal = 0x41, kIfe = 0x42, kLoop = 0x43, kRep = 0x44, kRet = 0x45,
};
// Condition test: bit 0 less than, bit 1 equal, bit 2 greater than 0
enum Cond : uint8_t { kFl = 0, kLt = 1, kEq = 2, kLe = 3, kGt = 4, kNe = 5, kGe = 6, kTr = 7 };
enum SrcType : uint8_t { kTemp = 0, kInput = 1, kConst = 2 };
// Result scale of word 2 bits 28-30
enum Scale : uint8_t { kX1 = 0, kX2 = 1, kX4 = 2, kX8 = 3, kD2 = 5, kD4 = 6, kD8 = 7 };
// Input registers of word 0 bits 13-16
enum Input : uint8_t { kWpos = 0, kCol0 = 1, kCol1 = 2, kFogc = 3, kTex0 = 4, kFacing = 14 };

constexpr uint8_t kSwzId = 0xe4; // IR order: component c in bits 2c..2c+1
constexpr uint32_t kBranchFlag = 1u << 31;

struct Src {
    uint8_t type = kInput, reg = 0, swz = kSwzId; // unused sources read input 0, as nouveau encodes them
    bool half = false, neg = false, abs = false;  // abs only on source 0
};

struct Insn {
    uint8_t op = kNop;
    uint8_t dst = 0, mask = 0;   // mask in IR order
    bool half = false;           // dst is H register dst
    bool no_dest = false;        // only the condition register takes the result
    bool sat = false, cc_set = false;
    uint8_t cond = kTr, cc_swz = kSwzId;
    uint8_t input = 0, unit = 0, scale = kX1, precision = 0;
    Src s[3];
    bool end = false;
    uint32_t w2 = 0, w3 = 0; // flow control: offsets and counts instead of sources 1 and 2
};

// Swizzle x in bits 9-10 up to w in 15-16: IR order
constexpr uint32_t src_field(const Src& s, bool nv40) {
    return static_cast<uint32_t>(s.type & 3) | static_cast<uint32_t>(s.reg & (nv40 ? 63 : 31)) << 2 |
           (s.half ? 1u << 8 : 0u) | static_cast<uint32_t>(s.swz) << 9 | (s.neg ? 1u << 17 : 0u);
}
constexpr bool has_const(const Insn& in) {
    if (in.op & 0x40) return false;
    for (const Src& s : in.s)
        if (s.type == kConst) return true;
    return false;
}

inline void encode(const Insn& in, bool nv40, uint32_t w[4]) {
    w[0] = (in.end ? 1u : 0u) | static_cast<uint32_t>(in.dst & (nv40 ? 63 : 31)) << 1 | (in.half ? 1u << 7 : 0u) |
           (in.cc_set ? 1u << 8 : 0u) | static_cast<uint32_t>(in.mask & 15) << 9 | static_cast<uint32_t>(in.input & 15) << 13 |
           static_cast<uint32_t>(in.unit & 15) << 17 | static_cast<uint32_t>(in.precision & 3) << 22 |
           static_cast<uint32_t>(in.op & 63) << 24 | (in.no_dest ? 1u << 30 : 0u) | (in.sat ? 1u << 31 : 0u);
    w[1] = static_cast<uint32_t>(in.cond & 7) << 18 | static_cast<uint32_t>(in.cc_swz) << 21;
    if (in.op & 0x40) {
        w[2] = in.w2 | kBranchFlag;
        w[3] = in.w3;
        return;
    }
    w[1] |= src_field(in.s[0], nv40) | (in.s[0].abs ? 1u << 29 : 0u);
    w[2] = src_field(in.s[1], nv40) | static_cast<uint32_t>(in.scale & 7) << 28;
    w[3] = src_field(in.s[2], nv40);
}

// REP / LOOP word 2: count in all three fields (nouveau nv40_fp_rep), end offset in word 3
constexpr uint32_t rep_w2(uint32_t count) { return count << 2 | count << 10 | count << 19; }

} // namespace fb::nv::fp::isa
