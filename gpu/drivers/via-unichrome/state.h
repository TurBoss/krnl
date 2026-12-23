// Fixed-function state of the pipe commands as VIA UniChrome 3D register values (mesa-remeber via_3d_reg.h, Mesa
// unichrome via_state.c, via_texcombine.c, via_tex.c and the DRM via_submit.c)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/shader/fmath.h"
#include "drivers/common/fixed_util.h"
#include "drivers/common/tnl.h"
#include "drivers/fb_drv.h"

namespace fb::unichrome {

namespace pipe = gpu::pipe;
namespace fm = gpu::fmath;
using abi::PipeEnvOp;
using abi::PipeEnvOperand;
using abi::PipeEnvSrc;
using abi::PipeFmt;
using abi::PipeTexTarget;
using namespace fb::fixed;

// TRANSET: the parameter type of the attributes that follow, the sub type (texture unit) above it
constexpr uint32_t kParaCmdVdata = 0x00u << 16, kParaNotTex = 0x01u << 16, kParaTex = 0x02u << 16;
constexpr uint32_t para_tex(uint32_t unit) { return kParaTex | unit << 24; }
constexpr uint32_t kParaTexGeneral = kParaTex | 0xfeu << 24;
constexpr uint32_t kDummy = 0xccccccccu, kPrimMark = 0xddddddddu; // fill and the start of a primitive (Mesa)

// NotTex sub addresses
constexpr uint32_t kHEnable = 0x00, kHZWBBasL = 0x10, kHZWBBasH = 0x11, kHZWBType = 0x12, kHZWTMD = 0x15, kHSTREF = 0x23, kHSTMD = 0x24;
constexpr uint32_t kHATMD = 0x33, kHABLCsat = 0x34, kHABLCop = 0x35, kHABLAsat = 0x36, kHABLAop = 0x37, kHABLRCa = 0x38, kHABLRFCa = 0x39;
constexpr uint32_t kHABLRCbias = 0x3a, kHABLRCb = 0x3b, kHABLRFCb = 0x3c, kHABLRAa = 0x3d, kHABLRAb = 0x3e;
constexpr uint32_t kHDBBasL = 0x40, kHDBBasH = 0x41, kHDBFM = 0x42, kHFBBMSKL = 0x43, kHROP = 0x44;
constexpr uint32_t kHFogLF = 0x50, kHFogCL = 0x51, kHFogCH = 0x52, kHClipTB = 0x70, kHClipLR = 0x71, kHLP = 0x78, kHLPRF = 0x79, kHPixGC = 0x7b;
// Tex sub addresses of a unit
constexpr uint32_t kTxL0BasL = 0x00, kTxL012BasH = 0x20, kTxL0Pit = 0x2b, kTxL0_5WE = 0x4b, kTxL0_5HE = 0x51, kTxL0OS = 0x77;
constexpr uint32_t kTxTB = 0x78, kTxMPMD = 0x79, kTxCLODu = 0x7a, kTxFM = 0x7b, kTxTBC = 0x7e, kTxTRAH = 0x7f;
constexpr uint32_t kTxTBLCsat = 0x80, kTxTBLCop = 0x81, kTxTBLMPfog = 0x82, kTxTBLAsat = 0x83, kTxTBLRCa = 0x85, kTxTBLRCb = 0x86;
constexpr uint32_t kTxTBLRCc = 0x87, kTxTBLRCbias = 0x88, kTxTBLRAa = 0x89, kTxTBLRFog = 0x8a;
constexpr uint32_t kTxSMD = 0x00; // TexGeneral

// HEnable
constexpr uint32_t kEnCW = 1u << 16, kEnST = 1u << 14, kEnZT = 1u << 13, kEnZW = 1u << 12, kEnAT = 1u << 11, kEnAW = 1u << 10;
constexpr uint32_t kEnSP = 1u << 9, kEnTXCH = 1u << 7, kEnTXMP = 1u << 6, kEnTXPP = 1u << 5, kEnCS = 1u << 3, kEnFOG = 1u << 2;
constexpr uint32_t kEnABL = 1u << 1, kEnDT = 1u << 0, kEnTex = kEnTXMP | kEnTXCH | kEnTXPP;
// HDBFM, HZWBType
constexpr uint32_t kDbRgb565 = 0x10000, kDbArgb4444 = 0x20000, kDbArgb1555 = 0x30000, kDbArgb8888 = 0x90000, kDbFmtMask = 0x7f0000, kDbPitchMask = 0x3fff;
constexpr uint32_t kZw16 = 0x00000, kZw32 = 0x20000, kZw24 = 0x30000, kZwFmtMask = 0x30000, kZOneAsFF = 1u << 21;
// HSTREF, HSTMD, HATMD, HZWTMD
constexpr uint32_t kStRefShift = 16, kStOpMaskShift = 8, kStFuncShift = 16, kStFailShift = 6, kStZFailShift = 3;
constexpr uint32_t kAtFuncShift = 8, kZFuncShift = 16;
// HROP: the logic operation as a truth table of source and destination (bit 2s+d), the alpha write mask below
constexpr uint32_t kRopShift = 8, kRopCopy = 0xc;

// Blending: (Ca * FCa + Cbias  op  Cb * FCb), each input of a source and modifiers (HC_XC_*, HC_XA_*)
constexpr uint32_t kXcCsrc = 0, kXcCdst = 1, kXcAsrc = 2, kXcAdst = 3, kXcFog = 4, kXcReg = 5, kXcMin = 6, kXcMax = 7, kXcSat = 8, kXcInv = 0x10;
constexpr uint32_t kXaZero = 0, kXaAsrc = 1, kXaAdst = 2, kXaFog = 3, kXaMin = 5, kXaMax = 7, kXaReg = 8, kXaFactorReg = 9, kXaInv = 0x10;
constexpr uint32_t kBlSat = 1u << 16, kBlSub = 1u << 14, kBlAShift = 10, kBlFAShift = 4, kBlBShift = 8, kBlFBShift = 2;

// Texture environment stages: (A * (B op C) + bias) << shift, colour inputs HC_XTC_*, alpha inputs HC_XTA_*
constexpr uint32_t kXtcZero = 0, kXtcDif = 1, kXtcSpec = 2, kXtcTex = 3, kXtcCur = 4, kXtcAlpha = 4, kXtcReg = 9, kXtcInv = 0x10;
constexpr uint32_t kXtaAdif = 0, kXtaFog = 1, kXtaAcur = 2, kXtaReg = 3, kXtaAtex = 4, kXtaInv = 0x08;
constexpr uint32_t kTbAShift = 14, kTbBShift = 7, kTbCShift = 0, kTbSat = 1u << 23;
// HTXnTBLCop: colour op, shift and bias, alpha op, bias and shift
constexpr uint32_t kTbCSub = 0x80000, kTbCShiftNo = 0x1000, kTbCShift1 = 0, kTbCShift2 = 0x800, kTbCBiasShift = 14;
constexpr uint32_t kTbASub = 0x80, kTbAShiftNo = 2, kTbAShift1 = 0, kTbAShift2 = 1;
constexpr uint32_t kTbABiasAdif = 0x00, kTbABiasAcur = 0x10, kTbABiasReg = 0x18, kTbABiasAtex = 0x20, kTbABiasInv = 0x40;
constexpr uint32_t kTbMPfogFog = 0x400000;
// HTXnTB filters, HTXnMPMD wraps, HTXnFM formats, HTXnL0OS
constexpr uint32_t kTbMinLinear = 0x400 | 0x10, kTbMagLinear = 0x2000 | 0x80, kTbMipNearest = 1, kTbMipLinear = 2;
constexpr uint32_t kWrapClamp = 1, kWrapRepeat = 2, kWrapMirror = 3, kWrapSShift = 16, kWrapTShift = 19;
constexpr uint32_t kTxRgb565 = 0x890000, kTxArgb1555 = 0x8a0000, kTxArgb4444 = 0x8b0000, kTxArgb8888 = 0x990000,
                   kTxRgba8880 = 0xd80000; // HTXnFM RGBA_32bpp, R in bits 31:24: X, B, G, R in memory
constexpr uint32_t kLvMaxShift = 6, kPitchExpShift = 20;
constexpr uint32_t kSmdDual = 1u << 3, kSmdCacheClear = 1;

// CmdA and CmdB of the vertex stream
constexpr uint32_t kCmdA = 0xee000000u, kCmdB = 0xec000000u, kCmdMask = 0xfe000000u;
constexpr uint32_t kPmTri = 0x20000, kShadeGouraud = 0x1000, kFire = 0x100000, kValidN = 0x200, kPlEnd = 0x100;
constexpr uint32_t kVmX = 0x4000, kVmY = 0x2000, kVmZ = 0x1000, kVmW = 0x800, kVmCd = 0x400, kVmCs = 0x200, kVmS = 0x100, kVmT = 0x80;

constexpr uint32_t kTexStages = 2, kTexLevels = 10, kMaxTexLog2 = 11, kMaxSurface = 2048, kMaxClip = 2047;
// Vertex data of one primitive: Mesa's command buffer of 32 KiB less its high water mark
constexpr uint32_t kPrimBytes = 32768 - 512;

inline uint32_t compare(abi::PipeCompare f) { return static_cast<uint32_t>(f) & 7u; } // GL order, as the engine

inline uint32_t dst_format(PipeFmt f) {
    switch (f) {
    case PipeFmt::kB5G6R5Unorm: return kDbRgb565;
    case PipeFmt::kB4G4R4A4Unorm: return kDbArgb4444;
    case PipeFmt::kB5G5R5A1Unorm: return kDbArgb1555;
    case PipeFmt::kB8G8R8A8Unorm: return kDbArgb8888;
    default: return 0;
    }
}
inline uint32_t tex_format(PipeFmt f) {
    switch (f) {
    case PipeFmt::kB5G6R5Unorm: return kTxRgb565;
    case PipeFmt::kB4G4R4A4Unorm: return kTxArgb4444;
    case PipeFmt::kB5G5R5A1Unorm: return kTxArgb1555;
    case PipeFmt::kB8G8R8A8Unorm: return kTxArgb8888;
    case PipeFmt::kX8B8G8R8Unorm: return kTxRgba8880;
    default: return 0;
    }
}
inline bool fmt_alpha(PipeFmt f) { return f != PipeFmt::kB5G6R5Unorm; }

// --- Texture layout: levels after each other, rows of a power of two of at least 32 bytes (Mesa viaSetTexImages) ---

inline uint32_t level_dim(uint32_t d, uint32_t l) { return d >> l ? d >> l : 1u; }
inline uint32_t pitch_log2(uint32_t row_bytes) {
    const uint32_t p = log2_floor(row_bytes > 32u ? row_bytes : 32u);
    return (1u << p) < row_bytes ? p + 1u : p;
}
inline bool tex_pot(const pipe::Texture& t) { return pow2(t.width) && pow2(t.height); }
inline uint32_t level_pitch(const pipe::Texture& t, uint32_t l) {
    const uint32_t row = level_dim(t.width, l) * pipe::fmt_info(t.fmt).bytes;
    return tex_pot(t) ? 1u << pitch_log2(row) : align_to(row, 16u);
}
inline uint64_t level_offset(const pipe::Texture& t, uint32_t l) {
    uint64_t o = 0;
    for (uint32_t i = 0; i < l; ++i) o += uint64_t{level_pitch(t, i)} * level_dim(t.height, i);
    return o;
}
inline bool flat_target(PipeTexTarget t) { return t == PipeTexTarget::k2D || t == PipeTexTarget::k1D; }
inline bool texture_ok(const pipe::Texture& t) {
    return flat_target(t.target) && t.depth == 1 && t.samples <= 1 && tex_format(t.fmt) && tex_pot(t) && t.width <= 1u << kMaxTexLog2 &&
           t.height <= 1u << kMaxTexLog2;
}

// --- Texture environments ---

// The registers of one stage
struct Stage {
    uint32_t csat = 0, cop = 0, asat = 0, rca = 0, rcb = 0, rcc = 0, rcbias = 0, raa = 0, rfog = 0;
    bool exact = true;
};

// Inputs of an argument: the colour input, the alpha input, the alpha bias input and the constants they read
struct Arg {
    uint32_t c = 0, a = 0, abias = 0;
    uint32_t rgb = 0, alpha = 0; // values of the constant registers, operands applied
    bool constant = false, ok = true;
};

inline uint32_t u8(float v) { return unorm8(v); }

// What an argument of stage s (GL unit u) reads; textures of other units are not inputs of a stage
inline Arg env_arg(const abi::PipeTexEnv& e, bool alpha_op, uint32_t i, uint32_t s, uint32_t u) {
    const uint32_t src = alpha_op ? e.src_a[i] : e.src_rgb[i], o = alpha_op ? e.operand_a[i] : e.operand_rgb[i];
    const bool inv = o == static_cast<uint32_t>(PipeEnvOperand::kOneMinusColor) || o == static_cast<uint32_t>(PipeEnvOperand::kOneMinusAlpha);
    const bool of_alpha = alpha_op || o >= static_cast<uint32_t>(PipeEnvOperand::kAlpha);
    Arg a;
    uint32_t c = kXtcZero, x = kXtaAdif, b = kTbABiasAdif;
    if (src == static_cast<uint32_t>(PipeEnvSrc::kTexture) || src == static_cast<uint32_t>(PipeEnvSrc::kTexture0) + u) {
        c = kXtcTex, x = kXtaAtex, b = kTbABiasAtex;
    } else if (src == static_cast<uint32_t>(PipeEnvSrc::kConstant)) {
        const uint32_t k[4] = {u8(e.constant[0]), u8(e.constant[1]), u8(e.constant[2]), u8(e.constant[3])};
        const uint32_t m = inv ? 0xffu : 0u;
        a.rgb = of_alpha ? (k[3] ^ m) * 0x010101u : ((k[0] ^ m) << 16 | (k[1] ^ m) << 8 | (k[2] ^ m));
        a.alpha = k[3] ^ m, a.constant = true;
        a.c = kXtcReg, a.a = kXtaReg, a.abias = kTbABiasReg;
        return a;
    } else if (src == static_cast<uint32_t>(PipeEnvSrc::kPrimary) || (src == static_cast<uint32_t>(PipeEnvSrc::kPrevious) && s == 0)) {
        c = kXtcDif, x = kXtaAdif, b = kTbABiasAdif;
    } else if (src == static_cast<uint32_t>(PipeEnvSrc::kPrevious)) {
        c = kXtcCur, x = kXtaAcur, b = kTbABiasAcur;
    } else {
        a.ok = false;
    }
    a.c = c + (of_alpha ? kXtcAlpha : 0u) + (inv ? kXtcInv : 0u);
    a.a = x | (inv ? kXtaInv : 0u), a.abias = b | (inv ? kTbABiasInv : 0u);
    return a;
}

// One stage from a GL environment (Mesa viaTexCombineState); exact false: the hardware has no such stage
inline Stage combine(const abi::PipeTexEnv& e, uint32_t s, uint32_t u) {
    Stage g;
    const auto op = static_cast<PipeEnvOp>(e.op_rgb), op_a = static_cast<PipeEnvOp>(e.op_a);
    Arg c[3], a[3];
    for (uint32_t i = 0; i < 3; ++i) {
        c[i] = env_arg(e, false, i, s, u), a[i] = env_arg(e, true, i, s, u);
        g.exact &= c[i].ok && a[i].ok;
    }
    // the colour clamping is overwhelmed at four times (Mesa), DOT3 is not known to work
    if (e.shift_rgb > 1u || e.shift_a > 1u) g.exact = false;
    constexpr uint32_t kOne = kXtcZero | kXtcInv;
    uint32_t col = kTbSat, alp = kTbSat, cop = 0, bias = 0;
    switch (op) {
    case PipeEnvOp::kReplace:
        col |= kOne << kTbAShift | c[0].c << kTbBShift, g.rcb = c[0].rgb;
        break;
    case PipeEnvOp::kModulate:
        col |= c[0].c << kTbAShift | c[1].c << kTbBShift, g.rca = c[0].rgb, g.rcb = c[1].rgb;
        break;
    case PipeEnvOp::kAdd:
    case PipeEnvOp::kSubtract:
    case PipeEnvOp::kAddSigned:
        if (op == PipeEnvOp::kSubtract) cop |= kTbCSub;
        col |= kOne << kTbAShift | c[0].c << kTbBShift | c[1].c << kTbCShift, g.rcb = c[0].rgb, g.rcc = c[1].rgb;
        if (op == PipeEnvOp::kAddSigned) cop |= kXtcReg << kTbCBiasShift, g.rcbias = 0xbfbfbfu; // -0.5
        break;
    case PipeEnvOp::kInterpolate:
        // arg0 * arg2 + arg1 * (1 - arg2) as arg2 * (arg0 - arg1) + arg1, or with arg0 and arg1 swapped and 1 - arg2 when
        // arg1 is a constant: inputs as the bias are exact, the constant register takes half values
        cop |= kTbCSub;
        if (c[1].constant && !c[0].constant) {
            Arg k = c[2];
            if (k.constant) k.rgb ^= 0xffffffu;
            else k.c ^= kXtcInv;
            col |= k.c << kTbAShift | c[1].c << kTbBShift | c[0].c << kTbCShift, g.rca = k.rgb, g.rcb = c[1].rgb, g.rcc = c[0].rgb;
            cop |= c[0].c << kTbCBiasShift;
        } else {
            col |= c[2].c << kTbAShift | c[0].c << kTbBShift | c[1].c << kTbCShift, g.rca = c[2].rgb, g.rcb = c[0].rgb, g.rcc = c[1].rgb;
            cop |= c[1].c << kTbCBiasShift, g.rcbias = c[1].rgb >> 1 & 0x7f7f7fu;
        }
        break;
    default: // the previous colour passes
        g.exact = false;
        col |= kOne << kTbAShift | (s ? kXtcCur : kXtcDif) << kTbBShift;
        break;
    }
    // alpha has no zero input: a constant register of 0 takes its place
    uint32_t ra = 0, ab = 0;
    switch (op_a) {
    case PipeEnvOp::kReplace:
        alp |= kXtaReg << kTbAShift | kXtaReg << kTbBShift | kXtaReg << kTbCShift;
        bias = a[0].abias, ab = a[0].alpha >> 1;
        break;
    case PipeEnvOp::kModulate:
        alp |= a[1].a << kTbAShift | a[0].a << kTbBShift | kXtaReg << kTbCShift;
        bias = kTbABiasReg, ra = a[1].alpha << 16 | a[0].alpha << 8;
        break;
    case PipeEnvOp::kAdd:
    case PipeEnvOp::kSubtract:
    case PipeEnvOp::kAddSigned:
        if (op_a == PipeEnvOp::kSubtract) cop |= kTbASub;
        alp |= kXtaReg << kTbAShift | a[0].a << kTbBShift | a[1].a << kTbCShift;
        bias = kTbABiasReg, ra = 0xffu << 16 | a[0].alpha << 8 | a[1].alpha, ab = op_a == PipeEnvOp::kAddSigned ? 0xbfu : 0u;
        break;
    case PipeEnvOp::kInterpolate:
        cop |= kTbASub;
        if (a[1].constant && !a[0].constant) {
            Arg k = a[2];
            if (k.constant) k.alpha ^= 0xffu;
            else k.a ^= kXtaInv;
            alp |= k.a << kTbAShift | a[1].a << kTbBShift | a[0].a << kTbCShift;
            ra = k.alpha << 16 | a[1].alpha << 8 | a[0].alpha, bias = a[0].abias;
        } else {
            alp |= a[2].a << kTbAShift | a[0].a << kTbBShift | a[1].a << kTbCShift;
            ra = a[2].alpha << 16 | a[0].alpha << 8 | a[1].alpha, bias = a[1].abias, ab = a[1].alpha >> 1;
        }
        break;
    default:
        g.exact = false;
        alp |= kXtaReg << kTbAShift | kXtaReg << kTbBShift | kXtaReg << kTbCShift, bias = s ? kTbABiasAcur : kTbABiasAdif;
        break;
    }
    static constexpr uint32_t kCShift[3] = {kTbCShiftNo, kTbCShift1, kTbCShift2}, kAShift[3] = {kTbAShiftNo, kTbAShift1, kTbAShift2};
    cop |= kCShift[e.shift_rgb < 3u ? e.shift_rgb : 0u] | kAShift[e.shift_a < 3u ? e.shift_a : 0u] | bias;
    g.csat = col, g.asat = alp, g.cop = cop, g.raa = ra, g.rfog = ab;
    return g;
}

// --- Blending ---

struct BlendRegs {
    uint32_t csat = 0, cop = 0, asat = 0, aop = 0, rfca = 0, rfcb = 0, raa = 0, rab = 0;
};

// A colour factor: its input and the constant register it reads; alpha-less targets read a destination alpha of one
inline uint32_t color_factor(abi::PipeBlendFactor f, bool dst_alpha, const float* k, uint32_t& reg, bool& ok) {
    using F = abi::PipeBlendFactor;
    const uint32_t ka = u8(k[3]) * 0x010101u, kc = u8(k[0]) << 16 | u8(k[1]) << 8 | u8(k[2]);
    reg = 0;
    switch (f) {
    case F::kZero: return kXcReg;
    case F::kOne: return kXcReg | kXcInv;
    case F::kSrcColor: return kXcCsrc;
    case F::kOneMinusSrcColor: return kXcCsrc | kXcInv;
    case F::kDstColor: return kXcCdst;
    case F::kOneMinusDstColor: return kXcCdst | kXcInv;
    case F::kSrcAlpha: return kXcAsrc;
    case F::kOneMinusSrcAlpha: return kXcAsrc | kXcInv;
    case F::kDstAlpha: return dst_alpha ? kXcAdst : kXcReg | kXcInv;
    case F::kOneMinusDstAlpha: return dst_alpha ? kXcAdst | kXcInv : kXcReg;
    case F::kConstColor: return reg = kc, kXcReg;
    case F::kOneMinusConstColor: return reg = kc, kXcReg | kXcInv;
    case F::kConstAlpha: return reg = ka, kXcReg;
    case F::kOneMinusConstAlpha: return reg = ka, kXcReg | kXcInv;
    case F::kSrcAlphaSaturate: return dst_alpha ? kXcSat : kXcReg;
    default: return ok = false, kXcReg;
    }
}
inline uint32_t alpha_factor(abi::PipeBlendFactor f, bool dst_alpha, const float* k, uint32_t& reg, bool& ok) {
    using F = abi::PipeBlendFactor;
    reg = 0;
    switch (f) {
    case F::kZero: return kXaFactorReg;
    case F::kOne:
    case F::kSrcAlphaSaturate: return kXaFactorReg | kXaInv;
    case F::kSrcColor:
    case F::kSrcAlpha: return kXaAsrc;
    case F::kOneMinusSrcColor:
    case F::kOneMinusSrcAlpha: return kXaAsrc | kXaInv;
    case F::kDstColor:
    case F::kDstAlpha: return dst_alpha ? kXaAdst : kXaFactorReg | kXaInv;
    case F::kOneMinusDstColor:
    case F::kOneMinusDstAlpha: return dst_alpha ? kXaAdst | kXaInv : kXaFactorReg;
    case F::kConstColor:
    case F::kConstAlpha: return reg = u8(k[3]), kXaFactorReg;
    case F::kOneMinusConstColor:
    case F::kOneMinusConstAlpha: return reg = u8(k[3]), kXaFactorReg | kXaInv;
    default: return ok = false, kXaFactorReg;
    }
}

// Ca = source, Cb = destination as Mesa has them; subtractions take the difference, the reverse one swaps the inputs, min
// and max are inputs of their own with factors of one and zero
inline BlendRegs blend_regs(const pipe::Blend& b, const float* k, bool dst_alpha, bool& ok) {
    using E = abi::PipeBlendEq;
    BlendRegs r;
    uint32_t sa = 0, da = 0, ca = kXcCsrc, cb = kXcCdst, aa = kXaAsrc, ab = kXaAdst;
    uint32_t sfc = color_factor(b.src_rgb, dst_alpha, k, r.rfca, ok), dfc = color_factor(b.dst_rgb, dst_alpha, k, r.rfcb, ok);
    uint32_t sfa = alpha_factor(b.src_a, dst_alpha, k, sa, ok), dfa = alpha_factor(b.dst_a, dst_alpha, k, da, ok);
    if (b.src_rgb == abi::PipeBlendFactor::kSrcAlphaSaturate && !dst_alpha) sfc = kXcReg, r.rfca = 0;
    if (b.eq_rgb == E::kReverseSubtract) {
        const uint32_t t = sfc, tr = r.rfca;
        ca = kXcCdst, cb = kXcCsrc, sfc = dfc, r.rfca = r.rfcb, dfc = t, r.rfcb = tr;
    } else if (b.eq_rgb == E::kMin || b.eq_rgb == E::kMax) {
        ca = b.eq_rgb == E::kMin ? kXcMin : kXcMax, sfc = kXcReg | kXcInv, dfc = kXcReg, r.rfca = r.rfcb = 0;
    }
    if (b.eq_a == E::kReverseSubtract) {
        const uint32_t t = sfa, tr = sa;
        aa = kXaAdst, ab = kXaAsrc, sfa = dfa, sa = da, dfa = t, da = tr;
    } else if (b.eq_a == E::kMin || b.eq_a == E::kMax) {
        aa = b.eq_a == E::kMin ? kXaMin : kXaMax, sfa = kXaFactorReg | kXaInv, dfa = kXaFactorReg, sa = da = 0;
    }
    const bool csub = b.eq_rgb == E::kSubtract || b.eq_rgb == E::kReverseSubtract, asub = b.eq_a == E::kSubtract || b.eq_a == E::kReverseSubtract;
    r.csat = kBlSat | ca << kBlAShift | sfc << kBlFAShift;
    r.cop = (csub ? kBlSub : 0u) | cb << kBlBShift | dfc << kBlFBShift;
    r.asat = kBlSat | aa << kBlAShift | sfa << kBlFAShift;
    r.aop = (asub ? kBlSub : 0u) | ab << kBlBShift | dfa << kBlFBShift;
    r.raa = sa << 8, r.rab = da;
    return r;
}

} // namespace fb::unichrome
