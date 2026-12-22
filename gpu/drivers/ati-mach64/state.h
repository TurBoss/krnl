// Fixed-function state of the pipe commands as ATI Mach64 (3D Rage Pro family) register values
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/shader/fmath.h"
#include "drivers/common/fixed_util.h"
#include "drivers/common/tnl.h"
#include "drivers/fb_drv.h"

namespace fb::mach64 {

namespace pipe = gpu::pipe;
namespace fm = gpu::fmath;
using abi::PipeEnvOp;
using abi::PipeEnvOperand;
using abi::PipeEnvSrc;
using abi::PipeFmt;
using abi::PipeTexTarget;
using namespace fb::fixed;

// Offsets in the register window: block 1 at 0x000, block 0 at 0x400 (Mesa/Linux mach64 numbering)
constexpr uint32_t kRegVertex1S = 0x240, kRegVertex2S = 0x260, kRegVertex3S = 0x280, kRegOneOverArea = 0x29c;
constexpr uint32_t kRegVertex3SecS = 0x2a0, kRegSetupCntl = 0x304, kRegVertex1SecS = 0x328, kRegVertex2SecS = 0x334;
constexpr uint32_t kRegGuiCntl = 0x178, kRegBmGuiTable = 0x1b8;
constexpr uint32_t kRegDstOffPitch = 0x500, kRegDstYX = 0x50c, kRegDstHeightWidth = 0x518, kRegDstCntl = 0x530;
constexpr uint32_t kRegZOffPitch = 0x548, kRegZCntl = 0x54c, kRegAlphaTstCntl = 0x550;
constexpr uint32_t kRegSrcOffPitch = 0x580, kRegSrcYX = 0x58c, kRegSrcWidth1 = 0x590, kRegSrcCntl = 0x5b4;
constexpr uint32_t kRegTex0Off = 0x5c0, kRegScale3dCntl = 0x5fc, kRegHostData0 = 0x600, kRegHostCntl = 0x640;
constexpr uint32_t kRegBmAddr = 0x648, kRegBmGuiTableCmd = 0x64c;
constexpr uint32_t kRegScLeftRight = 0x6a8, kRegScTopBottom = 0x6b4;
constexpr uint32_t kRegDpBkgdClr = 0x6c0, kRegDpFrgdClr = 0x6c4, kRegDpWriteMask = 0x6c8, kRegDpPixWidth = 0x6d0;
constexpr uint32_t kRegDpMix = 0x6d4, kRegDpSrc = 0x6d8, kRegClrCmpCntl = 0x708, kRegFifoStat = 0x710, kRegGuiStat = 0x738;
constexpr uint32_t kRegTexSizePitch = 0x770, kRegTexCntl = 0x774, kRegSecondaryTexOff = 0x778;
constexpr uint32_t kRegDpFogClr = kRegDpFrgdClr; // one register: 2D fills overwrite the fog colour

// DST_OFF_PITCH, SRC_OFF_PITCH, Z_OFF_PITCH: the offset in 8 bytes, the pitch in 8 pixels
inline uint32_t off_pitch(uint32_t off, uint32_t pitch_px) { return (pitch_px / 8u) << 22 | off >> 3; }

// Index of a register in the bus master stream; a header holds it and the count of the values that follow, less one
constexpr uint32_t dmareg(uint32_t reg) { return reg >= 0x400u ? (reg - 0x400u) >> 2 : (reg >> 2) | 0x100u; }
constexpr uint32_t dma_reg_of(uint32_t index) { return index & 0x100u ? (index & 0xffu) << 2 : 0x400u + (index << 2); }

constexpr uint32_t kTexLevels = 11, kMaxTexLog2 = 10, kMaxPitch = 4088, kMaxHeight = 16384;

// DP_PIX_WIDTH, also the formats of textures (DATATYPE)
constexpr uint32_t kPix8 = 2, kPix1555 = 3, kPix565 = 4, kPix24 = 5, kPix8888 = 6, kPix332 = 7, kPix4444 = 15;
constexpr uint32_t kPixHostMono = 0, kPixLsbFirst = 1u << 24;
constexpr uint32_t pix_width(uint32_t dst, uint32_t comp, uint32_t scale) {
    return dst | comp << 4 | dst << 8 | dst << 16 | scale << 28;
}
// DP_SRC, DP_MIX, DST_CNTL, SRC_CNTL, HOST_CNTL
constexpr uint32_t kBkgdSrcBkgd = 0, kBkgdSrcFrgd = 1, kBkgdSrc3d = 5, kFrgdSrcFrgd = 1u << 8, kFrgdSrcHost = 2u << 8, kFrgdSrcBlit = 3u << 8;
constexpr uint32_t kFrgdSrc3d = 5u << 8, kMonoSrcOne = 0, kMonoSrcHost = 2u << 16;
constexpr uint32_t kMixD = 3, kMixS = 7;
constexpr uint32_t kDstXLtoR = 1, kDstYTtoB = 2, kDst24Rot = 0x80;
constexpr uint32_t kSrcBmEnable = 1u << 8, kSrcBmSync = 1u << 9, kSrcBmSysToReg = 3u << 10;
constexpr uint32_t kHostByteAlign = 1;
// GUI_STAT, FIFO_STAT
constexpr uint32_t kGuiActive = 1, kFifoSlots = 0xffff;

// Z_CNTL
constexpr uint32_t kZEn = 1, kZMaskEn = 1u << 8;
// ALPHA_TST_CNTL
constexpr uint32_t kAlphaTestEn = 1, kAlphaDstZero = 0, kAlphaDstOne = 1u << 8, kAlphaDstSrc = 4u << 8, kAlphaDstDst = 6u << 8;
constexpr uint32_t kSpecularEn = 1u << 31;
// SCALE_3D_CNTL
constexpr uint32_t kScaleDynamicRange = 1, kDither2d = 1u << 1, kDitherEn = 1u << 2, kDitherReset = 1u << 3, kRoundEn = 1u << 4;
constexpr uint32_t kFcnTexture = 2u << 6, kFcnShade = 3u << 6, kTexCacheSplit = 1u << 9;
constexpr uint32_t kAlphaFogBlend = 1u << 11, kAlphaFogFog = 2u << 11, kBlendSat = 1u << 13;
constexpr uint32_t kLightReplace = 0, kLightModulate = 1u << 22, kLightAlphaDecal = 2u << 22;
constexpr uint32_t kMipDisable = 1u << 24, kBilinearMag = 1u << 25;
constexpr uint32_t kTexNearest = 0, kTexLinear = 2u << 26, kTexTrilinear = 3u << 26, kTexBlendMask = 3u << 26;
constexpr uint32_t kTexAlphaEn = 1u << 30;
constexpr uint32_t kBlendSrcShift = 16, kBlendDstShift = 19, kBlendMask = 0x3fu << 16;
// TEX_CNTL
constexpr uint32_t kComposite = 1u << 8, kCompModulate = 1u << 9, kCompBlendBilinear = 1u << 11, kCompFilterBilinear = 1u << 12;
constexpr uint32_t kCompAlpha = 1u << 13, kClampS = 1u << 17, kClampT = 1u << 18, kCacheFlush = 1u << 23;
constexpr uint32_t kSecClampS = 1u << 24, kSecClampT = 1u << 25, kCacheSize4k = 1u << 30, kSecondaryStw = 1u << 31;

// Positions are quarter pixels: Mesa adds 0.15 before it cuts them (fragment centres inside the cell)
constexpr float kSubpixel = 0.15f;
// The setup engine takes Z as 16.1 of the 16-bit buffer: depth * 65535 * 2, shifted by 15
constexpr float kZScale = 65535.0f * 2.0f;

inline uint32_t compare(abi::PipeCompare f) {
    constexpr uint8_t kFunc[8] = {0, 1, 3, 2, 5, 6, 4, 7};
    return kFunc[static_cast<uint32_t>(f) & 7u];
}

inline uint32_t dst_format(PipeFmt f) {
    switch (f) {
    case PipeFmt::kB5G5R5A1Unorm: return kPix1555;
    case PipeFmt::kB5G6R5Unorm: return kPix565;
    case PipeFmt::kB8G8R8A8Unorm: return kPix8888;
    default: return 0;
    }
}
inline uint32_t tex_format(PipeFmt f) {
    return f == PipeFmt::kB4G4R4A4Unorm ? kPix4444 : dst_format(f);
}
inline bool fmt_alpha(PipeFmt f) { return f != PipeFmt::kB5G6R5Unorm; }

// Blend factors the engine has, 0xff: none (SRC_ALPHA_SATURATE is SRCALPHA with the saturate bit)
inline uint32_t blend_src(abi::PipeBlendFactor f) {
    constexpr uint8_t kSrc[15] = {0, 1, 0xff, 0xff, 2, 3, 4, 5, 6, 7, 0xff, 0xff, 0xff, 0xff, 4};
    const auto i = static_cast<uint32_t>(f);
    return i < 15 ? kSrc[i] : 0xffu;
}
inline uint32_t blend_dst(abi::PipeBlendFactor f) {
    constexpr uint8_t kDst[10] = {0, 1, 2, 3, 0xff, 0xff, 4, 5, 6, 7};
    const auto i = static_cast<uint32_t>(f);
    return i < 10 ? kDst[i] : 0xffu;
}

// --- Texture layout: levels at multiples of 32 bytes, rows with a pitch of their width (Mesa mach64SetTexImages) ---

inline uint32_t level_dim(uint32_t d, uint32_t l) { return d >> l ? d >> l : 1u; }
inline uint32_t level_offset(const pipe::Texture& t, uint32_t l) {
    const uint32_t cpp = pipe::fmt_info(t.fmt).bytes;
    uint32_t o = 0;
    for (uint32_t i = 0; i < l; ++i) o += align_to(level_dim(t.width, i) * level_dim(t.height, i) * cpp, 32u);
    return o;
}
inline bool texture_ok(const pipe::Texture& t) {
    const bool flat = t.target == PipeTexTarget::k2D || t.target == PipeTexTarget::k1D;
    return flat && t.depth == 1 && t.samples <= 1 && tex_format(t.fmt) && pow2(t.width) && pow2(t.height) &&
           t.width <= 1u << kMaxTexLog2 && t.height <= 1u << kMaxTexLog2;
}
// The engine samples the whole chain down to 1x1 or only the base level
inline uint32_t full_levels(const pipe::Texture& t) {
    const uint32_t w = log2_floor(t.width), h = log2_floor(t.height);
    return (w > h ? w : h) + 1u;
}

// --- Texture environments: the light function of the primary texture and the composite of a second one ---

enum class Arg : uint8_t { kOther, kTex, kFrag, kOne };

struct Combine {
    uint32_t light = kLightModulate;
    bool alpha_tex = false; // TEX_MAP_AEN: the texture's alpha goes into the light function
    bool alpha_one = false; // the alpha of the result is one: that of a texture without alpha
    bool active = false;    // a texture changes the fragment
    bool composite = false; // the second unit composites into the first
    uint32_t prim = 0, sec = 0;
    bool comp_alpha = false;
    bool exact = true;
};

// What an argument of unit u's environment refers to; alpha-less formats read an alpha of one
inline Arg env_arg(uint32_t src, uint32_t operand, bool alpha_op, uint32_t u, bool tex_alpha, bool first) {
    const auto s = static_cast<PipeEnvSrc>(src);
    const auto o = static_cast<PipeEnvOperand>(operand);
    const bool tex = s == PipeEnvSrc::kTexture || src == static_cast<uint32_t>(PipeEnvSrc::kTexture0) + u;
    const bool frag = s == PipeEnvSrc::kPrimary || (s == PipeEnvSrc::kPrevious && first);
    const bool alpha_of_rgb = !alpha_op && o == PipeEnvOperand::kAlpha; // the alpha replicated into the colour
    if (o == PipeEnvOperand::kOneMinusColor || o == PipeEnvOperand::kOneMinusAlpha) return Arg::kOther;
    if (tex) return (alpha_op || alpha_of_rgb) && !tex_alpha ? Arg::kOne : alpha_of_rgb ? Arg::kOther : Arg::kTex;
    return frag && !alpha_of_rgb ? Arg::kFrag : Arg::kOther;
}

// One unit: REPLACE, MODULATE and ALPHA_DECAL of the light function with or without the texture's alpha
inline Combine combine_one(const abi::PipeTexEnv& e, uint32_t u, bool tex_alpha) {
    Combine c;
    c.prim = u, c.active = true;
    auto rgb = [&](uint32_t i) { return env_arg(e.src_rgb[i], e.operand_rgb[i], false, u, tex_alpha, true); };
    auto alpha = [&](uint32_t i) { return env_arg(e.src_a[i], e.operand_a[i], true, u, tex_alpha, true); };
    const auto op = static_cast<PipeEnvOp>(e.op_rgb), op_a = static_cast<PipeEnvOp>(e.op_a);
    auto pair = [](Arg a, Arg b, Arg x, Arg y) { return (a == x && b == y) || (a == y && b == x); };
    const bool scale = e.shift_rgb || e.shift_a;
    // alpha: the fragment's, the texture's or their product
    Arg a = Arg::kOther; // kFrag, kTex or kOther for the product
    bool alpha_ok = true;
    if (op_a == PipeEnvOp::kReplace && alpha(0) == Arg::kFrag) a = Arg::kFrag;
    else if (op_a == PipeEnvOp::kReplace && alpha(0) == Arg::kTex) a = Arg::kTex;
    else if (op_a == PipeEnvOp::kModulate && pair(alpha(0), alpha(1), Arg::kTex, Arg::kFrag)) a = Arg::kOther;
    else if (op_a == PipeEnvOp::kModulate && pair(alpha(0), alpha(1), Arg::kOne, Arg::kFrag)) a = Arg::kFrag;
    else if (op_a == PipeEnvOp::kReplace && alpha(0) == Arg::kOne) a = Arg::kOne, c.alpha_one = true;
    else alpha_ok = false, a = Arg::kFrag;
    if (op == PipeEnvOp::kReplace && rgb(0) == Arg::kTex) {
        c.light = kLightReplace, c.alpha_tex = a == Arg::kTex;
        alpha_ok &= a != Arg::kOther;
    } else if (op == PipeEnvOp::kModulate && pair(rgb(0), rgb(1), Arg::kTex, Arg::kFrag)) {
        c.light = kLightModulate, c.alpha_tex = a == Arg::kOther;
        alpha_ok &= a != Arg::kTex;
    } else if (op == PipeEnvOp::kInterpolate && rgb(0) == Arg::kTex && rgb(1) == Arg::kFrag &&
               env_arg(e.src_rgb[2], e.operand_rgb[2], true, u, tex_alpha, true) == Arg::kTex) {
        c.light = kLightAlphaDecal, c.alpha_tex = true; // the alpha of the result is the fragment's
        alpha_ok &= a == Arg::kFrag;
    } else if (op == PipeEnvOp::kInterpolate && rgb(0) == Arg::kTex && rgb(1) == Arg::kFrag &&
               env_arg(e.src_rgb[2], e.operand_rgb[2], true, u, tex_alpha, true) == Arg::kOne) {
        c.light = kLightReplace, c.alpha_tex = a == Arg::kTex; // the decal of an opaque texture
        alpha_ok &= a != Arg::kOther;
    } else if (op == PipeEnvOp::kReplace && rgb(0) == Arg::kFrag && (a == Arg::kFrag || a == Arg::kOne)) {
        c.active = false; // the fragment as it is, its alpha or one
    } else {
        c.exact = false;
    }
    c.exact &= alpha_ok && !scale;
    return c;
}

// Two units: the textures modulate each other, then the light function takes the fragment
inline Combine combine_two(const abi::PipeTexEnv& e0, const abi::PipeTexEnv& e1, uint32_t u0, uint32_t u1, bool a0, bool a1) {
    Combine c = combine_one(e0, u0, a0);
    c.sec = u1, c.composite = true, c.comp_alpha = a1;
    auto rgb = [&](uint32_t i) { return env_arg(e1.src_rgb[i], e1.operand_rgb[i], false, u1, a1, false); };
    auto prev = [](uint32_t s, uint32_t o) {
        return static_cast<PipeEnvSrc>(s) == PipeEnvSrc::kPrevious && static_cast<PipeEnvOperand>(o) == PipeEnvOperand::kColor;
    };
    auto prev_a = [](uint32_t s, uint32_t o) {
        return static_cast<PipeEnvSrc>(s) == PipeEnvSrc::kPrevious && static_cast<PipeEnvOperand>(o) == PipeEnvOperand::kAlpha;
    };
    const bool mod = static_cast<PipeEnvOp>(e1.op_rgb) == PipeEnvOp::kModulate &&
                     ((rgb(0) == Arg::kTex && prev(e1.src_rgb[1], e1.operand_rgb[1])) || (rgb(1) == Arg::kTex && prev(e1.src_rgb[0], e1.operand_rgb[0])));
    // the alpha of the result stays that of unit 0, which takes no texture alpha either
    const bool keep_a = static_cast<PipeEnvOp>(e1.op_a) == PipeEnvOp::kReplace && prev_a(e1.src_a[0], e1.operand_a[0]);
    const bool one_a = static_cast<PipeEnvOp>(e1.op_a) == PipeEnvOp::kModulate && !a1 &&
                       ((env_arg(e1.src_a[0], e1.operand_a[0], true, u1, a1, false) == Arg::kOne && prev_a(e1.src_a[1], e1.operand_a[1])) ||
                        (env_arg(e1.src_a[1], e1.operand_a[1], true, u1, a1, false) == Arg::kOne && prev_a(e1.src_a[0], e1.operand_a[0])));
    c.exact &= mod && (keep_a || one_a) && !c.alpha_tex && c.light != kLightAlphaDecal && c.active && !e1.shift_rgb && !e1.shift_a;
    c.comp_alpha = false, c.active = true;
    return c;
}

} // namespace fb::mach64
