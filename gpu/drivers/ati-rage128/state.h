// Fixed-function state of the pipe commands as ATI Rage 128 register values (Mesa r128, mesa-remeber DRM)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/shader/fmath.h"
#include "drivers/common/fixed_util.h"
#include "drivers/common/pm4.h"
#include "drivers/common/tnl.h"
#include "drivers/fb_drv.h"

namespace fb::r128 {

namespace pipe = gpu::pipe;
namespace fm = gpu::fmath;
using abi::PipeEnvOp;
using abi::PipeEnvOperand;
using abi::PipeEnvSrc;
using abi::PipeFmt;
using abi::PipeTexTarget;
using namespace fb::fixed;

// --- 2D engine ---
constexpr uint32_t kRegSrcPitchOffset = 0x1428, kRegDstPitchOffset = 0x142c, kRegSrcYX = 0x1434, kRegDstYX = 0x1438;
constexpr uint32_t kRegDstHeightWidth = 0x143c, kRegDpGuiMasterCntl = 0x146c, kRegDpBrushBkgd = 0x1478, kRegDpBrushFrgd = 0x147c;
constexpr uint32_t kRegDstBresErr = 0x1628, kRegDstBresInc = 0x162c, kRegDstBresDec = 0x1630, kRegAuxScCntl = 0x1660;
constexpr uint32_t kRegClrCmpCntl = 0x15c0, kRegDpSrcFrgd = 0x15d8, kRegDpSrcBkgd = 0x15dc, kRegScratch0 = 0x15e0, kRegScratch1 = 0x15e4;
constexpr uint32_t kRegDpCntl = 0x16c0, kRegDpDatatype = 0x16c4, kRegDpMix = 0x16c8, kRegDpWriteMask = 0x16cc;
constexpr uint32_t kRegDefaultOffset = 0x16e0, kRegDefaultPitch = 0x16e4, kRegDefaultScBottomRight = 0x16e8;
constexpr uint32_t kRegScTopLeft = 0x16ec, kRegScBottomRight = 0x16f0, kRegGuiStat = 0x1740, kRegPcGuiCtlstat = 0x1748;
constexpr uint32_t kRegDstWidthHeight = 0x1598, kRegHostData0 = 0x17c0, kRegHostDataLast = 0x17e0;
constexpr uint32_t kRegFence = kRegScratch1;

// DP_GUI_MASTER_CNTL
constexpr uint32_t kGmcSrcPitchOffset = 1u << 0, kGmcDstPitchOffset = 1u << 1, kGmcDstClipping = 1u << 3;
constexpr uint32_t kGmcBrushMono32Fgla = 9u << 4, kGmcBrushSolid = 13u << 4, kGmcBrushNone = 15u << 4, kGmcDstShift = 8;
constexpr uint32_t kGmcSrcMonoFgBg = 0, kGmcSrcColor = 3u << 12, kGmcRop3Shift = 16, kRop3S = 0xcc, kRop3P = 0xf0;
constexpr uint32_t kGmcSrcMemory = 2u << 24, kGmcSrcHost = 3u << 24, kGmc3dFcn = 1u << 27, kGmcClrCmpDis = 1u << 28;
constexpr uint32_t kGmcAuxClipDis = 1u << 29, kGmcWrMskDis = 1u << 30;
// DP_CNTL, DST/SRC_PITCH_OFFSET
constexpr uint32_t kDstLtoR = 1, kDstTtoB = 2, kPitchTile = 1u << 31;
// PC_GUI_CTLSTAT, GUI_STAT
constexpr uint32_t kPcFlushGui = 3, kPcRiGui = 1u << 2, kGuiActive = 1u << 31, kGuiFifoMask = 0xfff;

// Datatypes of DP_GUI_MASTER_CNTL, the screen and the textures
constexpr uint32_t kDt8 = 2, kDt1555 = 3, kDt565 = 4, kDt24 = 5, kDt8888 = 6, kDt332 = 7, kDt4444 = 15;

// DST_PITCH_OFFSET and friends: the pitch in 8 pixels (24 bpp: 8 bytes), the offset in 32 bytes
inline uint32_t pitch_offset(uint32_t off, uint32_t pitch_units) { return pitch_units / 8u << 21 | off >> 5; }

// --- CCE packets: PACKET0 writes count registers from reg on, ONE_REG_WR all of them to reg ---
constexpr uint32_t kPkt0OneReg = 0x8000, kPkt2 = 0x80000000u;
constexpr uint32_t pkt0(uint32_t reg, uint32_t count) { return pm4_type0(reg, count); }
constexpr uint32_t pkt1(uint32_t r0, uint32_t r1) { return 0x40000000u | (r1 >> 2) << 11 | r0 >> 2; }
constexpr uint32_t pkt3(uint32_t op, uint32_t count) { return pm4_type3(op, count); }
constexpr uint32_t kOpRndrGenIndxPrim = 0x23;
// 3D_RNDR_GEN_INDX_PRIM: vertex format and walk
constexpr uint32_t kVfRhw = 1, kVfDiffuse = 8, kVfSpec = 0x40, kVfST = 0x80, kVfST2 = 0x100;
constexpr uint32_t kPrimTriList = 4, kWalkList = 0x20, kWalkInd = 0x10;
constexpr uint32_t kVbAlign = 32, kMaxVbVerts = 0xffff;

// --- 3D context (r128_emit_context order) ---
constexpr uint32_t kRegDstPitchOffsetC = 0x1c80, kRegDpGuiMasterCntlC = 0x1c84, kRegScTopLeftC = 0x1c88, kRegScBottomRightC = 0x1c8c;
constexpr uint32_t kRegZOffsetC = 0x1c90, kRegZPitchC = 0x1c94, kRegZStenCntlC = 0x1c98, kRegTexCntlC = 0x1c9c;
constexpr uint32_t kRegMisc3dStateCntl = 0x1ca0, kRegTexClrCmpClr = 0x1ca4, kRegTexClrCmpMsk = 0x1ca8, kRegFogColorC = 0x1cac;
constexpr uint32_t kRegPrimTexCntlC = 0x1cb0, kRegPrimTexCombineC = 0x1cb4, kRegTexSizePitchC = 0x1cb8, kRegPrimTex0OffsetC = 0x1cbc;
constexpr uint32_t kRegSecTexCntlC = 0x1d00, kRegSecTexCombineC = 0x1d04, kRegSecTex0OffsetC = 0x1d08, kRegConstantColorC = 0x1d34;
constexpr uint32_t kRegPrimTexBorderC = 0x1d38, kRegSecTexBorderC = 0x1d3c, kRegStenRefMaskC = 0x1d40, kRegPlane3dMaskC = 0x1d44;
constexpr uint32_t kRegScale3dCntl = 0x1a00, kRegSetupCntl = 0x1bc4, kRegWindowXYOffset = 0x1bcc, kRegVcFpuSetup = 0x71c;
constexpr uint32_t kRegIwIndOff = 0x738;

// SCALE_3D_CNTL and MISC_3D_STATE_CNTL_REG (bits 12-26 in both)
constexpr uint32_t kScaleDitherTable = 1u << 1, kDitherInitReset = 1u << 3, kScale3dTexmapShade = 2u << 6, kScalePixReplicate = 1u << 8;
constexpr uint32_t kTexCacheSplit = 1u << 9, kCombAddClamp = 0, kCombSubClamp = 2u << 12, kFogTable = 1u << 14;
constexpr uint32_t kBlendSrcShift = 16, kBlendDstShift = 20, kAlphaTestShift = 24, kTexMapAlphaInTexture = 1u << 30;
constexpr uint32_t kTexCacheLine4qw = 1u << 31, kMiscScale3dTexmapShade = 2u << 8, kMiscPixReplicate = 1u << 10;
// TEX_CNTL_C
constexpr uint32_t kZEnable = 1, kZWrite = 1u << 1, kStencilEnable = 1u << 3, kTexmapEnable = 1u << 4, kSecTexmapEnable = 1u << 5;
constexpr uint32_t kFogEnable = 1u << 7, kDitherEnable = 1u << 8, kAlphaEnable = 1u << 9, kAlphaTestEnable = 1u << 10;
constexpr uint32_t kSpecEnable = 1u << 11, kTexCacheFlush = 1u << 23, kLodBiasShift = 24;
// Z_STEN_CNTL_C, Z_PITCH_C
constexpr uint32_t kZPix16 = 0, kZPix24 = 1u << 1, kZTestShift = 4, kStencilTestShift = 12, kSFailShift = 16, kZPassShift = 20;
constexpr uint32_t kZFailShift = 24, kZTile = 1u << 16;
// PRIM_TEX_CNTL_C, SEC_TEX_CNTL_C
constexpr uint32_t kMinShift = 1, kMagLinear = 1u << 4, kMipDisable = 1u << 7, kClampSShift = 8, kClampTShift = 11;
constexpr uint32_t kTexDtShift = 16, kSecSelectSecST = 1;
constexpr uint32_t kWrapRepeat = 0, kWrapMirror = 1, kWrapClamp = 2, kWrapBorder = 3;
// SETUP_CNTL, PM4_VC_FPU_SETUP (Mesa r128DDInitState)
constexpr uint32_t kSetupCntl = 4u << 3 | 1u << 14 | 3u << 16 | 1u << 18 | 1u << 19;
constexpr uint32_t kVcFpuSetup = 1u | 3u << 1 | 3u << 3 | 2u << 5 | 1u << 7 | 1u << 8 | 1u << 9 | 1u << 14;

constexpr uint32_t kTexLevels = 11, kMaxTexLog2 = 10, kMaxPitch = 8184, kMaxCoord = 8191, kMaxTarget = 4096;
constexpr uint32_t kTilePx = 64, kTileLines = 64, kTilingR128 = 1; // ColorSurf::tiling of tiled colour BOs

// The compare functions of Z, stencil and the alpha test in GL order (abi::PipeCompare)
inline uint32_t compare(abi::PipeCompare f) {
    constexpr uint8_t kFunc[8] = {0, 1, 3, 2, 5, 6, 4, 7};
    return kFunc[static_cast<uint32_t>(f) & 7u];
}

inline uint32_t dst_format(PipeFmt f) {
    switch (f) {
    case PipeFmt::kB5G5R5A1Unorm: return kDt1555;
    case PipeFmt::kB5G6R5Unorm: return kDt565;
    case PipeFmt::kB8G8R8A8Unorm: return kDt8888;
    default: return 0;
    }
}
// UNVERIFIED: RGB332 textures from Mesa r128_texstate.c:54 (MESA_FORMAT_B2G3R3_UNORM, r128_reg.h:1182)
inline uint32_t tex_format(PipeFmt f) { return f == PipeFmt::kB4G4R4A4Unorm ? kDt4444 : f == PipeFmt::kB2G3R3Unorm ? kDt332 : dst_format(f); }
inline bool fmt_alpha(PipeFmt f) { return f != PipeFmt::kB5G6R5Unorm && f != PipeFmt::kB2G3R3Unorm; }
inline uint32_t depth_cpp(PipeFmt f) { return f == PipeFmt::kZ16Unorm ? 2u : f == PipeFmt::kZ24UnormS8Uint ? 4u : 0u; }

// Blend factors of MISC_3D_STATE_CNTL_REG, 0xff: none; SRC_ALPHA_SATURATE only as a source
inline uint32_t blend_factor(abi::PipeBlendFactor f, bool src) {
    constexpr uint8_t kF[15] = {0, 1, 2, 3, 8, 9, 4, 5, 6, 7, 0xff, 0xff, 0xff, 0xff, 10};
    const auto i = static_cast<uint32_t>(f);
    if (i == 14 && !src) return 0xffu;
    return i < 15 ? kF[i] : 0xffu;
}

// --- Texture layout: levels at multiples of 32 bytes, rows with a pitch of their width (Mesa r128_mt_create) ---

inline bool texture_ok(const pipe::Texture& t) {
    const bool flat = t.target == PipeTexTarget::k2D || t.target == PipeTexTarget::k1D;
    return flat && t.depth == 1 && t.samples <= 1 && tex_format(t.fmt) && pow2(t.width) && pow2(t.height) &&
           t.width <= 1u << kMaxTexLog2 && t.height <= 1u << kMaxTexLog2;
}

// --- Texture environments: one combiner per unit takes a colour factor and an input factor (r128_texstate.c) ---

constexpr uint32_t kCombDis = 0, kCombCopy = 1, kCombCopyInp = 2, kCombModulate = 3, kCombModulate2x = 4, kCombModulate4x = 5;
constexpr uint32_t kCombAdd = 6, kCombAddSigned = 7, kCombBlendVertex = 8, kCombBlendTexture = 9, kCombBlendConst = 10;
constexpr uint32_t kCombBlendPrev = 12, kCombAddSigned2x = 14, kCombFcnMsb = 1u << 8;
constexpr uint32_t kCfConst = 0, kCfNConst = 1u << 4, kCfTex = 4u << 4, kCfNTex = 5u << 4, kCfAlpha = 6u << 4, kCfNAlpha = 7u << 4;
constexpr uint32_t kCfPrev = 8u << 4;
constexpr uint32_t kIfConstColor = 2u << 10, kIfConstAlpha = 3u << 10, kIfIntColor = 4u << 10, kIfIntAlpha = 5u << 10;
constexpr uint32_t kIfPrevColor = 8u << 10, kIfPrevAlpha = 9u << 10;
constexpr uint32_t kCombAShift = 14, kAfTexAlpha = 6u << 18, kAfNTexAlpha = 7u << 18;
constexpr uint32_t kIaConstAlpha = 1u << 25, kIaIntAlpha = 2u << 25, kIaPrevAlpha = 4u << 25;
constexpr uint32_t kNoArg = 0xffffffffu;

struct CombArgs {
    PipeEnvSrc src[3];
    PipeEnvOperand op[3];
};

inline uint32_t color_factor(PipeEnvSrc s, PipeEnvOperand o, bool tex_alpha) {
    switch (s) {
    case PipeEnvSrc::kTexture:
        if (o == PipeEnvOperand::kColor) return kCfTex;
        if (o == PipeEnvOperand::kOneMinusColor) return kCfNTex;
        if (!tex_alpha) return kNoArg;
        return o == PipeEnvOperand::kAlpha ? kCfAlpha : kCfNAlpha;
    case PipeEnvSrc::kConstant:
        return o == PipeEnvOperand::kColor ? kCfConst : o == PipeEnvOperand::kOneMinusColor ? kCfNConst : kNoArg;
    case PipeEnvSrc::kPrevious: return o == PipeEnvOperand::kColor ? kCfPrev : kNoArg;
    default: return kNoArg;
    }
}
inline uint32_t input_factor(PipeEnvSrc s, PipeEnvOperand o) {
    const bool a = o == PipeEnvOperand::kAlpha;
    if (o != PipeEnvOperand::kColor && !a) return kNoArg;
    switch (s) {
    case PipeEnvSrc::kPrimary: return a ? kIfIntAlpha : kIfIntColor;
    case PipeEnvSrc::kConstant: return a ? kIfConstAlpha : kIfConstColor;
    case PipeEnvSrc::kPrevious: return a ? kIfPrevAlpha : kIfPrevColor;
    default: return kNoArg;
    }
}
inline uint32_t alpha_factor(PipeEnvSrc s, PipeEnvOperand o, bool tex_alpha) {
    if (s != PipeEnvSrc::kTexture || !tex_alpha) return kNoArg;
    return o == PipeEnvOperand::kAlpha ? kAfTexAlpha : kAfNTexAlpha;
}
inline uint32_t alpha_input(PipeEnvSrc s, PipeEnvOperand o) {
    if (o != PipeEnvOperand::kAlpha) return kNoArg;
    switch (s) {
    case PipeEnvSrc::kPrimary: return kIaIntAlpha;
    case PipeEnvSrc::kConstant: return kIaConstAlpha;
    case PipeEnvSrc::kPrevious: return kIaPrevAlpha;
    default: return kNoArg;
    }
}

// Two arguments of a commutative function, the previous stage preferably as the input
inline bool commute(const CombArgs& a, bool tex_alpha, bool alpha, uint32_t& f, uint32_t& i) {
    const uint32_t first = a.src[0] == PipeEnvSrc::kPrevious ? 1u : 0u;
    for (uint32_t n = 0; n < 2; ++n) {
        const uint32_t k = n ^ first;
        f = alpha ? alpha_factor(a.src[k], a.op[k], tex_alpha) : color_factor(a.src[k], a.op[k], tex_alpha);
        i = alpha ? alpha_input(a.src[!k], a.op[!k]) : input_factor(a.src[!k], a.op[!k]);
        if (f != kNoArg && i != kNoArg) return true;
    }
    return false;
}

inline bool same_arg(const CombArgs& a, uint32_t i, uint32_t j) { return a.src[i] == a.src[j] && a.op[i] == a.op[j]; }

// r128CombineColor: plain chips have no weight of the texture colour (the GL_BLEND function of the Pro)
inline bool combine_color(const abi::PipeTexEnv& e, CombArgs a, bool tex_alpha, bool plain, uint32_t input, uint32_t& out) {
    uint32_t f = kCfTex, i = input, func;
    auto replace = [&] {
        func = kCombCopyInp, i = input_factor(a.src[0], a.op[0]);
        if (i == kNoArg) {
            func = kCombCopy, i = input, f = color_factor(a.src[0], a.op[0], tex_alpha);
            if (f == kNoArg) return false;
        }
        return true;
    };
    const bool alpha_w = a.op[2] == PipeEnvOperand::kAlpha || a.op[2] == PipeEnvOperand::kOneMinusAlpha;
    switch (static_cast<PipeEnvOp>(e.op_rgb)) {
    case PipeEnvOp::kInterpolate:
        if (e.shift_rgb) return false;
        if (a.op[2] == PipeEnvOperand::kOneMinusAlpha || a.op[2] == PipeEnvOperand::kOneMinusColor) {
            const PipeEnvSrc s = a.src[0];
            const PipeEnvOperand o = a.op[0];
            a.src[0] = a.src[1], a.op[0] = a.op[1], a.src[1] = s, a.op[1] = o;
        }
        if (same_arg(a, 0, 1) || (a.src[2] == PipeEnvSrc::kTexture && !tex_alpha && alpha_w)) {
            if (!replace()) return false;
            break;
        }
        if (alpha_w) {
            switch (a.src[2]) {
            case PipeEnvSrc::kTexture: func = kCombBlendTexture; break;
            case PipeEnvSrc::kPrimary: func = kCombBlendVertex; break;
            case PipeEnvSrc::kConstant: func = kCombBlendConst; break;
            case PipeEnvSrc::kPrevious: func = kCombBlendPrev; break;
            default: return false;
            }
        } else {
            if (a.src[2] != PipeEnvSrc::kTexture || plain) return false;
            func = kCombModulate2x | kCombFcnMsb;
        }
        f = color_factor(a.src[0], a.op[0], tex_alpha), i = input_factor(a.src[1], a.op[1]);
        if (f == kNoArg || i == kNoArg) return false;
        break;
    case PipeEnvOp::kReplace:
        if (e.shift_rgb || !replace()) return false;
        break;
    case PipeEnvOp::kModulate:
        func = e.shift_rgb == 2 ? kCombModulate4x : e.shift_rgb == 1 ? kCombModulate2x : kCombModulate;
        if (!commute(a, tex_alpha, false, f, i)) return false;
        break;
    case PipeEnvOp::kAdd:
        if (e.shift_rgb || !commute(a, tex_alpha, false, f, i)) return false;
        func = kCombAdd;
        break;
    case PipeEnvOp::kAddSigned:
        if (e.shift_rgb > 1 || !commute(a, tex_alpha, false, f, i)) return false;
        func = e.shift_rgb ? kCombAddSigned2x : kCombAddSigned;
        break;
    default: return false;
    }
    out = func | f | i;
    return true;
}

// r128CombineAlpha
inline bool combine_alpha(const abi::PipeTexEnv& e, CombArgs a, bool tex_alpha, uint32_t input, uint32_t& out) {
    uint32_t f = kAfTexAlpha, i = input, func;
    auto replace = [&] {
        func = kCombCopyInp, i = alpha_input(a.src[0], a.op[0]);
        if (i == kNoArg) {
            func = kCombCopy, i = input, f = alpha_factor(a.src[0], a.op[0], tex_alpha);
            if (f == kNoArg) return false;
        }
        return true;
    };
    switch (static_cast<PipeEnvOp>(e.op_a)) {
    case PipeEnvOp::kInterpolate:
        if (e.shift_a) return false;
        if (a.src[2] == PipeEnvSrc::kTexture && !tex_alpha) {
            if (a.op[2] == PipeEnvOperand::kOneMinusAlpha) a.src[0] = a.src[1], a.op[0] = a.op[1];
        } else if (!same_arg(a, 0, 1)) {
            return false;
        }
        if (!replace()) return false;
        break;
    case PipeEnvOp::kReplace:
        if (e.shift_a || !replace()) return false;
        break;
    case PipeEnvOp::kModulate:
        func = e.shift_a == 2 ? kCombModulate4x : e.shift_a == 1 ? kCombModulate2x : kCombModulate;
        if (!commute(a, tex_alpha, true, f, i)) return false;
        break;
    case PipeEnvOp::kAdd:
        if (e.shift_a || !commute(a, tex_alpha, true, f, i)) return false;
        func = kCombAdd;
        break;
    case PipeEnvOp::kAddSigned:
        if (e.shift_a > 1 || !commute(a, tex_alpha, true, f, i)) return false;
        func = e.shift_a ? kCombAddSigned2x : kCombAddSigned;
        break;
    default: return false;
    }
    out = func << kCombAShift | f | i;
    return true;
}

// The combiner of hardware unit `stage` for the environment of GL unit u; the first stage's previous is the fragment.
// alpha_one: the alpha of the constant colour stands for the alpha of one of a texture without alpha
inline bool combine_unit(const abi::PipeTexEnv& e, uint32_t u, uint32_t stage, bool tex_alpha, bool plain, uint32_t& out, bool& constant,
                         bool& alpha_one) {
    CombArgs rgb, alpha;
    constant = alpha_one = false;
    auto args = [](uint32_t op) {
        const auto o = static_cast<PipeEnvOp>(op);
        return o == PipeEnvOp::kReplace ? 1u : o == PipeEnvOp::kInterpolate ? 3u : 2u;
    };
    const uint32_t nrgb = args(e.op_rgb), na = args(e.op_a);
    for (uint32_t k = 0; k < 3; ++k) {
        auto src = [&](uint32_t s) {
            auto v = static_cast<PipeEnvSrc>(s);
            if (s == static_cast<uint32_t>(PipeEnvSrc::kTexture0) + u) v = PipeEnvSrc::kTexture;
            else if (s >= static_cast<uint32_t>(PipeEnvSrc::kTexture0)) v = PipeEnvSrc::kTexture0; // another unit's: none
            if (v == PipeEnvSrc::kPrevious && !stage) v = PipeEnvSrc::kPrimary;
            return v;
        };
        rgb.src[k] = src(e.src_rgb[k]), rgb.op[k] = static_cast<PipeEnvOperand>(e.operand_rgb[k]);
        alpha.src[k] = src(e.src_a[k]), alpha.op[k] = static_cast<PipeEnvOperand>(e.operand_a[k]);
        constant |= (k < nrgb && rgb.src[k] == PipeEnvSrc::kConstant) || (k < na && alpha.src[k] == PipeEnvSrc::kConstant);
    }
    // the alpha of a texture without one is one: modulating by it copies the other argument
    abi::PipeTexEnv ea = e;
    if (!tex_alpha && static_cast<PipeEnvOp>(e.op_a) == PipeEnvOp::kModulate)
        for (uint32_t k = 0; k < 2; ++k)
            if (alpha.src[k] == PipeEnvSrc::kTexture && alpha.op[k] == PipeEnvOperand::kAlpha) {
                ea.op_a = static_cast<uint32_t>(PipeEnvOp::kReplace), alpha.src[0] = alpha.src[1 - k], alpha.op[0] = alpha.op[1 - k];
                break;
            }
    if (!tex_alpha) {
        auto one = [&alpha_one](CombArgs& a, uint32_t n) {
            for (uint32_t k = 0; k < n; ++k)
                if (a.src[k] == PipeEnvSrc::kTexture && a.op[k] == PipeEnvOperand::kAlpha) a.src[k] = PipeEnvSrc::kConstant, alpha_one = true;
        };
        one(alpha, static_cast<PipeEnvOp>(ea.op_a) == PipeEnvOp::kReplace ? 1u : na < 3u ? na : 2u), one(rgb, nrgb < 3u ? nrgb : 2u);
    }
    uint32_t c, a;
    if (!combine_color(e, rgb, tex_alpha, plain, stage ? kIfPrevColor : kIfIntColor, c)) return false;
    if (!combine_alpha(ea, alpha, tex_alpha, stage ? kIaPrevAlpha : kIaIntAlpha, a)) return false;
    out = c | a;
    return true;
}

} // namespace fb::r128
