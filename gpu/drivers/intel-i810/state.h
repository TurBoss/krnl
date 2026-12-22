// intel-i810: 3D state words, texture layout and the three combiner stages (Mesa i810 i810_3d_reg.h, i810texstate.c)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/intel-i810/i810_internal.h"

namespace fb::i810 {

using abi::PipeEnvOp;
using abi::PipeEnvSrc;
using abi::PipeTexTarget;

// --- Instructions of the 3D engine ---
constexpr uint32_t kGfx = 0x3u << 29;
constexpr uint32_t kOpColorStages = kGfx | 0x0u << 24, kOpAlphaStages = kGfx | 0x1u << 24, kOpLcs = kGfx | 0x2u << 24;
constexpr uint32_t kOpBool1 = kGfx | 0x3u << 24, kOpBool2 = kGfx | 0x4u << 24, kOpVertexFmt = kGfx | 0x5u << 24;
constexpr uint32_t kOpAntialias = kGfx | 0x6u << 24, kOpPvRule = kGfx | 0x7u << 24, kOpSrcDestMono = kGfx | 0x8u << 24;
constexpr uint32_t kOpZbiasAlpha = kGfx | 0x14u << 24, kOpFogColor = kGfx | 0x15u << 24, kOpPrimitive = kGfx | 0x1fu << 24;
constexpr uint32_t kOp1c = kGfx | 0x1cu << 24, kOp1d = kGfx | 0x1du << 24;
constexpr uint32_t kOpMapTexels = kOp1c | 0x0u << 19, kOpMapCoordSets = kOp1c | 0x1u << 19, kOpMapFilter = kOp1c | 0x2u << 19;
constexpr uint32_t kOpMapLodLimits = kOp1c | 0x3u << 19, kOpMapLodCtl = kOp1c | 0x4u << 19, kOpScissor = kOp1c | 0x10u << 19;
constexpr uint32_t kOpColorFactor = kOp1d | 0x01u << 16, kOpMapInfo = kOp1d | 0x2u, kOpDrawRect = kOp1d | 0x80u << 16 | 3u;
constexpr uint32_t kOpScissorInfo = kOp1d | 0x81u << 16 | 1u, kOpStipple = kOp1d | 0x83u << 16, kOpDestVars = kOp1d | 0x85u << 16;

// Combiner stages
constexpr uint32_t kMcUpdateDest = 1u << 19, kMcUpdateArg1 = 1u << 17, kMcUpdateArg2 = 1u << 11, kMcUpdateOp = 1u << 5;
constexpr uint32_t kMaUpdateArg1 = 1u << 18, kMaUpdateArg2 = 1u << 12, kMaUpdateOp = 1u << 5;
constexpr uint32_t kMcArg1Shift = 12, kMaArg1Shift = 13, kArg2Shift = 6, kStageShift = 20;
constexpr uint32_t kArgOne = 0x0u << 2, kArgFactor = 0x1u << 2, kArgIterated = 0x3u << 2, kArgSpecular = 0x4u << 2;
constexpr uint32_t kArgCurrent = 0x5u << 2, kArgTex0 = 0x6u << 2, kArgTex1 = 0x7u << 2, kArgReplicate = 2, kArgInvert = 1;
constexpr uint32_t kOpDisable = 0x0, kOpArg1 = 0x1, kOpModulate = 0x3, kOpAdd = 0x6, kOpAddSigned = 0x7, kOpBlendIter = 0x8;
constexpr uint32_t kOpBlendFactor = 0xa, kOpBlendTex0A = 0x10, kOpBlendTex1A = 0x11, kOpBlendTex0C = 0x12, kOpBlendTex1C = 0x13;
constexpr uint32_t kOpSubtract = 0x14;
constexpr uint32_t kStages = 3;

// LINEWIDTH_CULL_SHADE, BOOL_1, BOOL_2, VERTEX_FMT, MAP_TEXELS
constexpr uint32_t kLcsUpdateZ = 1u << 20, kLcsUpdateWidth = 1u << 15, kLcsWidth1 = 0x2u << 12, kLcsUpdateInterp = 0xaa0u;
constexpr uint32_t kLcsUpdateCull = 1u << 3, kLcsCullOff = 1u;
constexpr uint32_t kB1Updates = 0xaaaaau, kB1Spec = 1u << 8, kB1Fog = 1u << 6, kB1AlphaTest = 1u << 4, kB1Blend = 1u << 2, kB1ZTest = 1u;
constexpr uint32_t kB1AlphaSetup = 1u << 16;
constexpr uint32_t kB2Updates = 0x2aa0au, kB2MapCache = 1u << 16, kB2FbWrite = 1u << 2, kB2ZbWrite = 1u;
constexpr uint32_t kVfSpecFog = 1u << 7, kVfRgba = 1u << 6, kVfXyzw = 0x2u << 1;
constexpr uint32_t kMtUpdate1 = 1u << 15, kMtEnable1 = 1u << 14, kMtCoord1 = 1u << 11, kMtMap1 = 1u << 8;
constexpr uint32_t kMtUpdate0 = 1u << 7, kMtEnable0 = 1u << 6;
constexpr uint32_t kPvRule = 0x400u | 0x200u | 0x100u | 0x40u | 0x20u | 0x10u | 0x4u | 0x2u; // PV_RULE as Mesa i810InitState
constexpr uint32_t kAaDefault = (1u << 13) | (1u << 11) | (1u << 9) | (1u << 8) | (1u << 6) | (1u << 4) | (1u << 2);
constexpr uint32_t kSdmUpdate = (1u << 13) | (1u << 11) | (1u << 5);
constexpr uint32_t kZaUpdate = (1u << 22) | (1u << 13) | (1u << 8), kZaRefReserved = 0x7;
constexpr uint32_t kFogReserved = (0x7u << 16) | (0x3u << 8) | 0x3u;
constexpr uint32_t kStippleEnable = 1u << 16;
constexpr uint32_t kDr1ClipEnable = 0, kScUpdate = 2, kScEnable = 1, kDvPf565 = 0x2u << 8;
constexpr uint32_t kDestAddrMask = 0x03fff000u;

// Maps
constexpr uint32_t kMi1Fmt16 = 0x2u << 24, kMi1Pf565 = 0x0u << 21, kMi1Pf1555 = 0x1u << 21, kMi1Pf4444 = 0x2u << 21, kMi1PfAy88 = 0x3u << 21;
// MI1 bit 9 (Mesa MI1_TILED_SURFACE, X walk) for maps behind X-major fences, as the i810 XvMC client samples them
constexpr uint32_t kMi1Tiled = 1u << 9, kMi2Log2 = 1u << 31;
constexpr uint32_t kMcsUpdateNorm = 1u << 15, kMcsNorm = 1u << 14, kMcsUpdateV = 1u << 7, kMcsUpdateU = 1u << 3;
constexpr uint32_t kWrapRepeat = 0, kWrapMirror = 1, kWrapClamp = 2;
constexpr uint32_t kMfUpdateAniso = 1u << 12, kMfUpdateMip = 1u << 9, kMfUpdateMag = 1u << 5, kMfUpdateMin = 1u << 2;
constexpr uint32_t kMipNone = 0, kMipNearest = 1, kMipDither = 2, kMipLinear = 3, kMfMagLinear = 1u << 3, kMfMinLinear = 1u;
constexpr uint32_t kMlcUpdateBias = 1u << 7, kMlcDither12 = 0x3u << 8, kMllUpdateMax = 1u << 13, kMllUpdateMin = 1u << 4;

constexpr uint32_t kMaxTarget = 2048, kMaxTexLog2 = 10, kMaxRect = 512, kTexLevels = kMaxTexLog2 + 1u;
constexpr uint32_t kMaxPrimDwords = 1023; // DRI1: a 4 KiB vertex buffer with its header

inline uint32_t compare_code(abi::PipeCompare c) { return static_cast<uint32_t>(c) + 1u; } // never 1 .. always 8

inline uint32_t tex_format(PipeFmt f) {
    switch (f) {
    case PipeFmt::kB5G6R5Unorm: return kMi1Fmt16 | kMi1Pf565;
    case PipeFmt::kB5G5R5A1Unorm: return kMi1Fmt16 | kMi1Pf1555;
    case PipeFmt::kB4G4R4A4Unorm: return kMi1Fmt16 | kMi1Pf4444;
    case PipeFmt::kR8G8Unorm: return kMi1Fmt16 | kMi1PfAy88; // luminance in the low, alpha in the high byte
    default: return 0;
    }
}

// The swizzle the format samples with: AY88 gives luminance and alpha, 565 an alpha of one
inline bool swizzle_ok(const pipe::Texture& t) {
    const uint8_t* s = t.swizzle;
    if (t.fmt == PipeFmt::kR8G8Unorm) return s[0] == abi::kPipeSwzR && s[1] == abi::kPipeSwzR && s[2] == abi::kPipeSwzR && s[3] == abi::kPipeSwzG;
    const bool a = s[3] == abi::kPipeSwzA || (t.fmt == PipeFmt::kB5G6R5Unorm && s[3] == abi::kPipeSwz1);
    return s[0] == abi::kPipeSwzR && s[1] == abi::kPipeSwzG && s[2] == abi::kPipeSwzB && a;
}

// Pitch codes: of DESTBUFFER_INFO and Z_BUFFER_INFO (512 to 4 KiB), of MAP_INFO (8 << code)
inline int32_t dest_pitch_code(uint32_t pitch) {
    for (uint32_t c = 0; c < 4u; ++c)
        if (pitch == 512u << c) return static_cast<int32_t>(c);
    return -1;
}
inline uint32_t map_pitch_code(uint32_t pitch) { return log2_floor(pitch) - 3u; }

// Depth and render-target pitch: a power of two from 512 bytes
inline uint32_t dest_pitch(uint32_t width) { return pow2_ceil(width * 2u < 512u ? 512u : width * 2u); }

// Textures: levels below each other at the pitch of level 0, the smallest power of two from 32 bytes (i810SetTexImages);
// textures that may be drawn to get the 512 bytes of a render target, unless their use says they are only sampled
inline bool sampled_only(uint32_t use) {
    return use && !(use & (abi::kTexUseTarget | abi::kTexUseDepth | abi::kTexUseScanout | abi::kTexUseStorage));
}
struct Layout {
    uint32_t width, height, levels, pitch;
    bool tiled = false; // all levels in X tiles behind one fence: Z16 and the textures that are drawn to
    explicit Layout(const pipe::Texture& t) : width(t.width), height(t.height), levels(t.levels) {
        pitch = pow2_ceil(width * 2u < 32u ? 32u : width * 2u);
        if (!sampled_only(t.use) || t.fmt == PipeFmt::kZ16Unorm) pitch = pitch < 512u ? 512u : pitch;
        tiled = (t.fmt == PipeFmt::kZ16Unorm || (t.use & (abi::kTexUseTarget | abi::kTexUseDepth))) && pitch <= 4096u &&
                tiled_bytes(pitch, rows());
    }
    Layout(uint32_t w, uint32_t h, uint32_t l, uint32_t p) : width(w), height(h), levels(l), pitch(p) {}
    static uint32_t dim(uint32_t v, uint32_t l) { return v >> l ? v >> l : 1u; }
    uint64_t offset(uint32_t l) const {
        uint64_t o = 0;
        for (uint32_t i = 0; i < l; ++i) o += uint64_t{pitch} * dim(height, i);
        return o;
    }
    uint32_t rows() const { return static_cast<uint32_t>(offset(levels) / pitch); }
    uint64_t bytes() const { return tiled ? tiled_bytes(pitch, rows()) : offset(levels); }
};

inline Layout layout_of(const pipe::Surface& s) {
    pipe::Texture t;
    t.fmt = s.fmt, t.width = s.tex_width, t.height = s.tex_height, t.levels = s.levels, t.use = s.use;
    return Layout(t);
}

// --- Combiner ---

// Hardware maps of the units: the units with textures in order, at most two
struct Maps {
    uint32_t n = 0;
    uint32_t unit[2] = {};
    int32_t of_unit[abi::kPipeFixedUnits];
    Maps() {
        for (int32_t& m : of_unit) m = -1;
    }
};

struct Combiner {
    uint32_t color[kStages] = {}, alpha[kStages] = {};
    uint32_t nc = 0, na = 0;
    bool factor_set = false;
    uint32_t factor = 0;
};

// One texture unit's environment into stages (i810UpdateTexEnvCombine); false: the hardware has no such stage
inline bool env_stages(const FbDev* dev, const pipe::State& st, const Maps& maps, uint32_t map, Combiner& c) {
    const uint32_t unit = maps.unit[map];
    const abi::PipeTexEnv& e = st.ff->unit[unit].env;
    const bool first = c.nc == 0 && c.na == 0;
    auto tex_arg = [&](uint32_t src, uint32_t& m) {
        if (src == static_cast<uint32_t>(PipeEnvSrc::kTexture)) return m = map, true;
        const uint32_t u = src - static_cast<uint32_t>(PipeEnvSrc::kTexture0);
        if (u >= abi::kPipeFixedUnits || maps.of_unit[u] < 0) return false;
        return m = static_cast<uint32_t>(maps.of_unit[u]), true;
    };
    auto uses_constant = [&](uint32_t src) { return src == static_cast<uint32_t>(PipeEnvSrc::kConstant); };
    uint32_t ca[3] = {kArgOne, kArgOne, kArgOne}, aa[3] = {kArgIterated, kArgIterated, kArgIterated};
    const auto op_rgb = static_cast<PipeEnvOp>(e.op_rgb), op_a = static_cast<PipeEnvOp>(e.op_a);
    const uint32_t nargs_rgb = op_rgb == PipeEnvOp::kReplace ? 1u : op_rgb == PipeEnvOp::kInterpolate ? 3u : 2u;
    const uint32_t nargs_a = op_a == PipeEnvOp::kReplace ? 1u : op_a == PipeEnvOp::kInterpolate ? 3u : 2u;
    for (uint32_t i = 0; i < nargs_rgb; ++i) {
        const uint32_t src = e.src_rgb[i], opd = e.operand_rgb[i] & 3u;
        uint32_t m = 0;
        if (src == static_cast<uint32_t>(PipeEnvSrc::kTexture) || src >= static_cast<uint32_t>(PipeEnvSrc::kTexture0)) {
            if (!tex_arg(src, m)) return false;
            ca[i] = m ? kArgTex1 : kArgTex0;
        } else if (uses_constant(src)) {
            ca[i] = kArgFactor;
        } else if (src == static_cast<uint32_t>(PipeEnvSrc::kPrimary)) {
            ca[i] = kArgIterated;
        } else {
            ca[i] = first ? kArgIterated : kArgCurrent;
        }
        ca[i] |= (opd & 1u ? kArgInvert : 0u) | (opd & 2u ? kArgReplicate : 0u);
    }
    for (uint32_t i = 0; i < nargs_a; ++i) {
        const uint32_t src = e.src_a[i], opd = e.operand_a[i] & 1u;
        uint32_t m = 0;
        if (src == static_cast<uint32_t>(PipeEnvSrc::kTexture) || src >= static_cast<uint32_t>(PipeEnvSrc::kTexture0)) {
            if (!tex_arg(src, m)) return false;
            aa[i] = m ? kArgTex1 : kArgTex0;
        } else if (uses_constant(src)) {
            aa[i] = kArgFactor;
        } else if (src == static_cast<uint32_t>(PipeEnvSrc::kPrimary)) {
            aa[i] = kArgIterated;
        } else {
            aa[i] = first ? kArgIterated : kArgCurrent;
        }
        aa[i] |= opd ? kArgInvert : 0u;
    }
    bool constant = false;
    for (uint32_t i = 0; i < 3u; ++i) constant |= (i < nargs_rgb && uses_constant(e.src_rgb[i])) || (i < nargs_a && uses_constant(e.src_a[i]));
    uint32_t cop = 0, aop = 0, shift_c = e.shift_rgb & 3u, shift_a = e.shift_a & 3u;
    switch (op_rgb) {
    case PipeEnvOp::kReplace: cop = kOpArg1; break;
    case PipeEnvOp::kModulate: cop = kOpModulate + shift_c, shift_c = 0; break;
    case PipeEnvOp::kAdd: cop = kOpAdd; break;
    case PipeEnvOp::kAddSigned: cop = kOpAddSigned; break;
    case PipeEnvOp::kSubtract: cop = kOpSubtract; break;
    case PipeEnvOp::kInterpolate:
        if (ca[2] & kArgInvert) {
            const uint32_t t = ca[0];
            ca[0] = ca[1], ca[1] = t, ca[2] &= ~kArgInvert;
        }
        switch (ca[2]) {
        case kArgOne:
        case kArgOne | kArgReplicate: cop = kOpArg1, ca[1] = kArgOne; break;
        case kArgFactor | kArgReplicate: cop = kOpBlendFactor; break;
        case kArgIterated | kArgReplicate: cop = kOpBlendIter; break;
        case kArgTex0: cop = kOpBlendTex0C; break;
        case kArgTex0 | kArgReplicate: cop = kOpBlendTex0A; break;
        case kArgTex1: cop = kOpBlendTex1C; break;
        case kArgTex1 | kArgReplicate: cop = kOpBlendTex1A; break;
        default: return false; // by the constant or primary colour, or the previous result
        }
        break;
    default: return false;
    }
    switch (op_a) {
    case PipeEnvOp::kReplace: aop = kOpArg1; break;
    case PipeEnvOp::kModulate: aop = kOpModulate + shift_a, shift_a = 0; break;
    case PipeEnvOp::kAdd: aop = kOpAdd; break;
    case PipeEnvOp::kAddSigned: aop = kOpAddSigned; break;
    case PipeEnvOp::kSubtract: aop = kOpSubtract; break;
    case PipeEnvOp::kInterpolate:
        if (aa[2] & kArgInvert) {
            const uint32_t t = aa[0];
            aa[0] = aa[1], aa[1] = t, aa[2] &= ~kArgInvert;
        }
        switch (aa[2]) {
        case kArgOne: aop = kOpArg1, aa[1] = kArgIterated; break;
        case kArgFactor: aop = kOpBlendFactor; break;
        case kArgIterated: aop = kOpBlendIter; break;
        case kArgTex0: aop = kOpBlendTex0A; break;
        case kArgTex1: aop = kOpBlendTex1A; break;
        default: return false;
        }
        break;
    default: return false;
    }
    const uint32_t extra = (shift_c ? 1u : 0u), extra_a = (shift_a ? 1u : 0u);
    if (c.nc + 1u + extra > kStages || c.na + 1u + extra_a > kStages) return false;
    c.color[c.nc] = kOpColorStages | c.nc << kStageShift | kMcUpdateDest | kMcUpdateArg1 | ca[0] << kMcArg1Shift | kMcUpdateArg2 |
                    ca[1] << kArg2Shift | kMcUpdateOp | cop;
    c.alpha[c.na] = kOpAlphaStages | c.na << kStageShift | kMaUpdateArg1 | aa[0] << kMaArg1Shift | kMaUpdateArg2 | aa[1] << kArg2Shift |
                    kMaUpdateOp | aop;
    ++c.nc, ++c.na;
    if (shift_c) // the other operations scale in a stage of their own
        c.color[c.nc] = kOpColorStages | c.nc << kStageShift | kMcUpdateDest | kMcUpdateArg1 | kArgCurrent << kMcArg1Shift | kMcUpdateArg2 |
                        kArgOne << kArg2Shift | kMcUpdateOp | (kOpModulate + shift_c),
        ++c.nc;
    if (shift_a)
        c.alpha[c.na] = kOpAlphaStages | c.na << kStageShift | kMaUpdateArg1 | kArgCurrent << kMaArg1Shift | kMaUpdateArg2 | kArgOne << kArg2Shift |
                        kMaUpdateOp | (kOpModulate + shift_a),
        ++c.na;
    if (constant) {
        const uint32_t f = pack_constant(e.constant);
        if (c.factor_set && f != c.factor) note(dev, "texture environment colour of each unit");
        if (!c.factor_set) c.factor = f, c.factor_set = true;
    }
    return true;
}

// Pass stages until colour and alpha have as many and at least one, then a disabled stage (i810UpdateTextureState)
inline void finish_stages(Combiner& c) {
    while (c.nc == 0 || c.nc < c.na) {
        c.color[c.nc] = kOpColorStages | c.nc << kStageShift | kMcUpdateDest | kMcUpdateArg1 | (c.nc ? kArgCurrent : kArgIterated) << kMcArg1Shift |
                        kMcUpdateArg2 | kArgOne << kArg2Shift | kMcUpdateOp | kOpArg1;
        ++c.nc;
    }
    while (c.na < c.nc) {
        const uint32_t a = c.na ? kArgCurrent : kArgIterated;
        c.alpha[c.na] = kOpAlphaStages | c.na << kStageShift | kMaUpdateArg1 | a << kMaArg1Shift | kMaUpdateArg2 | a << kArg2Shift | kMaUpdateOp | kOpArg1;
        ++c.na;
    }
    for (uint32_t s = c.nc; s < kStages; ++s) {
        c.color[s] = kOpColorStages | s << kStageShift | kMcUpdateDest | kMcUpdateArg1 | kArgOne << kMcArg1Shift | kMcUpdateArg2 | kArgOne << kArg2Shift |
                     kMcUpdateOp | kOpDisable;
        c.alpha[s] = kOpAlphaStages | s << kStageShift | kMaUpdateArg1 | kArgCurrent << kMaArg1Shift | kMaUpdateArg2 | kArgCurrent << kArg2Shift |
                     kMaUpdateOp | kOpArg1;
    }
}

// --- Fragments ---

// SRC_DEST_MONO factors; without destination alpha it reads as one (Mesa i810BlendFuncSeparate)
inline uint32_t blend_factor(const FbDev* dev, abi::PipeBlendFactor f, bool dst) {
    using F = abi::PipeBlendFactor;
    switch (f) {
    case F::kZero: return 1;
    case F::kOne: return 2;
    case F::kSrcColor: return 3;
    case F::kOneMinusSrcColor: return 4;
    case F::kSrcAlpha: return 5;
    case F::kOneMinusSrcAlpha: return 6;
    case F::kDstAlpha: return 2;
    case F::kOneMinusDstAlpha: return 1;
    case F::kDstColor: return 9;
    case F::kOneMinusDstColor: return 0xa;
    case F::kSrcAlphaSaturate: // min(As, 1 - Ad) with Ad one
        if (!dst) return 1;
        break;
    default: break;
    }
    note(dev, "blend factor");
    return dst ? 1u : 2u;
}

} // namespace fb::i810
