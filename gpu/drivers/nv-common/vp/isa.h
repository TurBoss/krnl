// NV40 vertex program instruction encoding, as run by Tegra 2/3 and NV4x
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

// Field positions: grate docs/vertex-shader-isa.md "Instruction word encoding" and nouveau nv40_vertprog.h
// (mesa-grate src/gallium/drivers/grate/vp/nv40_vertprog.h:37-170); checked against NVIDIA cgc output and the
// hardware-tested grate assembler programs (nv-common/test/vp_test.cc). Word 0 holds bits 127..96.
namespace fb::nv::vp::isa {

// Opcodes: mesa-grate vp/nvfx_vp.h:24-56 (nouveau nvfx_shader.h), grate src/libgrate/vpe_vliw.h:15-61
enum VecOp : uint8_t {
    kVNop = 0, kVMov = 1, kVMul = 2, kVAdd = 3, kVMad = 4, kVDp3 = 5, kVDph = 6, kVDp4 = 7, kVDst = 8, kVMin = 9,
    kVMax = 10, kVSlt = 11, kVSge = 12, kVArl = 13, kVFrc = 14, kVFlr = 15, kVSeq = 16, kVSfl = 17, kVSgt = 18,
    kVSle = 19, kVSne = 20, kVStr = 21, kVSsg = 22, kVArr = 23, kVAra = 24,
};
enum ScaOp : uint8_t {
    kSNop = 0, kSMov = 1, kSRcp = 2, kSRcc = 3, kSRsq = 4, kSExp = 5, kSLog = 6, kSLit = 7, kSBra = 9, kSCal = 11,
    kSRet = 12, kSLg2 = 13, kSEx2 = 14, kSSin = 15, kSCos = 16, kSPushA = 19, kSPopA = 20,
};
// Condition test: bit 0 less than, bit 1 equal, bit 2 greater than 0 (mesa-grate vp/nvfx_vp.h:72-79)
enum Cond : uint8_t { kFl = 0, kLt = 1, kEq = 2, kLe = 3, kGt = 4, kNe = 5, kGe = 6, kTr = 7 };
enum SrcType : uint8_t { kUndef = 0, kTemp = 1, kAttr = 2, kConst = 3 };

constexpr uint8_t kNoReg = 63;    // destination register that writes nothing (vector and scalar)
constexpr uint8_t kNoExport = 31; // export index that writes nothing
constexpr uint8_t kSwzId = 0xe4;  // swizzles in IR order: component c in bits 2c..2c+1

struct Src {
    uint8_t type = kAttr, reg = 0, swz = kSwzId; // unused sources read attribute 0, as NVIDIA's compiler encodes them
    bool neg = false, abs = false;
};

// One instruction. Masks in IR order (bit 0 = x). The scalar operation reads only source C.
struct Insn {
    uint8_t vop = kVNop, sop = kSNop;
    uint8_t vdst = kNoReg, sdst = kNoReg, vmask = 0, smask = 0;
    uint8_t exp = kNoExport;
    bool exp_vec = false;              // the export takes the vector result, else the scalar one
    bool sat = false;                  // both results clamped to [0, 1]
    bool cc_set = false;               // condition register cc_reg takes the result
    bool pred = false;                 // writes only where the condition holds (not set on branches)
    uint8_t cc_reg = 0, cond = kTr, cc_swz = kSwzId;
    uint8_t attr = 0;                  // the instruction's single attribute fetch
    uint16_t cidx = 0;                 // and constant fetch, 10 bits
    bool attr_rel = false, const_rel = false, exp_rel = false;
    uint8_t addr = 0;                  // A0 component added by relative addressing
    Src s[3];                          // A, B, C
    uint16_t target = 0;               // BRA, CAL: instruction address in the C swizzle field
    bool end = false;
};

// 17-bit source field: negate 16, swizzle x 15:14 .. w 9:8, register 7:2, type 1:0
constexpr uint32_t src_field(const Src& s) {
    uint32_t f = static_cast<uint32_t>(s.type & 3) | static_cast<uint32_t>(s.reg & 63) << 2 | (s.neg ? 1u << 16 : 0u);
    for (uint32_t c = 0; c < 4; ++c) f |= static_cast<uint32_t>((s.swz >> (2 * c)) & 3) << (14 - 2 * c);
    return f;
}
// Mask and condition swizzle bit orders run from x at the top
constexpr uint32_t hw_mask(uint8_t m) { return (m & 1) << 3 | (m & 2) << 1 | (m & 4) >> 1 | (m & 8) >> 3; }

inline void encode(const Insn& in, uint8_t branch_bits, uint32_t w[4]) {
    const uint32_t a = src_field(in.s[0]), b = src_field(in.s[1]), c = src_field(in.s[2]);
    uint32_t ccs = 0;
    for (uint32_t k = 0; k < 4; ++k) ccs |= static_cast<uint32_t>((in.cc_swz >> (2 * k)) & 3) << (8 - 2 * k);
    w[0] = (in.exp_vec ? 1u << 30 : 0) | (in.cc_set ? 1u << 29 | 1u << 14 : 0) | (in.exp_rel ? 1u << 28 : 0) |
           (in.attr_rel ? 1u << 27 : 0) | (in.sat ? 1u << 26 : 0) | static_cast<uint32_t>(in.cc_reg & 1) << 25 |
           (in.s[2].abs ? 1u << 23 : 0) | (in.s[1].abs ? 1u << 22 : 0) | (in.s[0].abs ? 1u << 21 : 0) |
           static_cast<uint32_t>(in.vdst & 63) << 15 | (in.pred ? 1u << 13 : 0) | static_cast<uint32_t>(in.cond & 7) << 10 |
           ccs | (in.addr & 3u);
    w[1] = static_cast<uint32_t>(in.sop & 31) << 27 | static_cast<uint32_t>(in.vop & 31) << 22 |
           static_cast<uint32_t>(in.cidx & 0x3ff) << 12 | static_cast<uint32_t>(in.attr & 15) << 8 | a >> 9;
    w[2] = (a & 0x1ff) << 23 | b << 6 | c >> 11;
    w[3] = (c & 0x7ff) << 21 | hw_mask(in.smask) << 17 | hw_mask(in.vmask) << 13 | static_cast<uint32_t>(in.sdst & 63) << 7 |
           static_cast<uint32_t>(in.exp & 31) << 2 | (in.const_rel ? 2u : 0) | (in.end ? 1u : 0);
    if (in.sop == kSBra || in.sop == kSCal) { // address from bit 29: Tegra 36..29 (grate vpe_vliw.h:122)
        const uint32_t hi = (1u << (branch_bits - 3)) - 1;
        w[2] = (w[2] & ~hi) | (in.target >> 3 & hi);
        w[3] = (w[3] & 0x1fffffffu) | static_cast<uint32_t>(in.target & 7) << 29;
    }
}

// NV30 layout (nouveau nv30_vertprog.h:63-171): one temp destination for both units with a write mask each, separate
// output write masks, 4-bit temps, 15-bit sources, 8-bit constant index, no saturation, one condition register; the
// branch address shares word 3 with the output register. Word 3 bit 11 goes with output writes as in nouveau
// (nvfx_vertprog.c:271-275, meaning unknown).
constexpr uint32_t src_field_nv30(const Src& s) {
    uint32_t f = static_cast<uint32_t>(s.type & 3) | static_cast<uint32_t>(s.reg & 15) << 2 | (s.neg ? 1u << 14 : 0u);
    for (uint32_t c = 0; c < 4; ++c) f |= static_cast<uint32_t>((s.swz >> (2 * c)) & 3) << (12 - 2 * c);
    return f;
}
constexpr uint8_t kNv30Scratch = 15;
inline void encode_nv30(const Insn& in, uint32_t w[4]) {
    const uint32_t a = src_field_nv30(in.s[0]), b = src_field_nv30(in.s[1]), c = src_field_nv30(in.s[2]);
    const bool branch = in.sop == kSBra || in.sop == kSCal || in.sop == kSRet;
    const bool vout = in.exp != kNoExport && in.exp_vec, sout = in.exp != kNoExport && !in.exp_vec;
    // a condition update without a destination writes the scratch temp 15: the write mask selects the components
    const bool vcc = in.cc_set && in.vop && in.vdst == kNoReg && !vout;
    const bool scc = in.cc_set && !in.vop && in.sop && in.sdst == kNoReg && !sout;
    const bool vtemp = in.vdst != kNoReg || in.vop == kVArl || vcc, stemp = (in.sdst != kNoReg && !branch) || scc;
    const uint8_t temp = in.vop == kVArl ? 0 : in.vdst != kNoReg ? in.vdst : in.sdst != kNoReg && !branch ? in.sdst : vcc || scc ? kNv30Scratch : 0;
    uint32_t ccs = 0;
    for (uint32_t k = 0; k < 4; ++k) ccs |= static_cast<uint32_t>((in.cc_swz >> (2 * k)) & 3) << (9 - 2 * k);
    w[0] = (in.attr_rel ? 1u << 27 : 0) | (in.s[2].abs ? 1u << 23 : 0) | (in.s[1].abs ? 1u << 22 : 0) |
           (in.s[0].abs ? 1u << 21 : 0) | static_cast<uint32_t>(temp & 15) << 16 | (in.cc_set ? 1u << 15 : 0) |
           (in.pred ? 1u << 14 : 0) | static_cast<uint32_t>(in.cond & 7) << 11 | ccs | (in.addr & 3u) << 1 |
           static_cast<uint32_t>(in.sop >> 4 & 1);
    w[1] = static_cast<uint32_t>(in.sop & 15) << 28 | static_cast<uint32_t>(in.vop & 31) << 23 |
           static_cast<uint32_t>(in.cidx & 0xff) << 14 | static_cast<uint32_t>(in.attr & 15) << 9 | a >> 6;
    w[2] = (a & 0x3f) << 26 | b << 11 | c >> 4;
    w[3] = (c & 0xf) << 28 | (stemp ? hw_mask(in.smask) << 24 : 0) | (vtemp ? hw_mask(in.vmask) << 20 : 0) |
           (sout ? hw_mask(in.smask) << 16 : 0) | (vout ? hw_mask(in.vmask) << 12 : 0) | (in.const_rel ? 2u : 0) |
           (in.end ? 1u : 0);
    if (vout || sout) w[3] |= static_cast<uint32_t>(in.exp & 31) << 2 | 0x800;
    if (branch) w[3] |= static_cast<uint32_t>(in.target & 0x1ff) << 2;
}

} // namespace fb::nv::vp::isa
