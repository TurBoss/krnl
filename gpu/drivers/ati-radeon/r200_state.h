// Fixed-function state of the pipe commands as ATI Radeon R200 register values (8500/9100, 9000, 9200, 9100 IGP), for
// vertices in window coordinates without the TCL engine
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/ati-radeon/state.h"

namespace fb::radeon::r200 {

constexpr uint32_t kUnits = 6, kMaxDim = 2048;

// Registers of the 3D state, in the order they are sent; those of a texture unit kUnitRegs apart, with the combiner
// stage of the same number among them
enum RegId : uint32_t {
    kPpCntl, kPpCntlX, kPpMisc, kPpFogColor, kRbBlendCntl, kRbCBlend, kRbABlend, kRbBlendColor, kRbDepthOffset, kRbDepthPitch,
    kRbZsCntl, kRbCntl, kRbColorOffset, kReWidthHeight, kRbColorPitch, kSeCntl, kReCntl, kRbStencilRef, kRbRopCntl, kRbPlaneMask,
    kRbDepthXy, kVapCntlStatus, kVapCntl, kVtxFmt0, kVtxFmt1, kVteCntl, kVtxStateCntl, kReTopLeft, kReMisc, kReAuxScissor,
    kTamDebug3, kTriPerf, kPerfCntl, kUnit0,
};
enum UnitRegId : uint32_t {
    kTxFilter, kTxFormat, kTxFormatX, kTxSize, kTxPitch, kTxBorder, kTxFaces, kTxMulti, kTxOffset, kTxFaceOffset1,
    kTxFactor = kTxFaceOffset1 + 5, kTxCBlend, kTxCBlend2, kTxABlend, kTxABlend2, kUnitRegs,
};
constexpr uint32_t kStateRegs = kUnit0 + kUnits * kUnitRegs;

constexpr uint32_t reg_addr(uint32_t i) {
    constexpr uint16_t kAddr[kUnit0] = {0x1c38, 0x2cc4, 0x1c14, 0x1c18, 0x1c20, 0x3220, 0x321c, 0x3218, 0x1c24, 0x1c28, 0x1c2c,
                                        0x1c3c, 0x1c40, 0x1c44, 0x1c48, 0x1c4c, 0x1c50, 0x1d7c, 0x1d80, 0x1d84, 0x1d60, 0x2140, 0x2080,
                                        0x2088, 0x208c, 0x20b0, 0x2180, 0x26c0, 0x26c4, 0x26f0, 0x2d9c, 0x2cf8, 0x2cfc};
    if (i < kUnit0) return kAddr[i];
    const uint32_t u = (i - kUnit0) / kUnitRegs, r = (i - kUnit0) % kUnitRegs;
    if (r <= kTxMulti) return 0x2c00u + u * 0x20u + r * 4u;
    if (r <= kTxFaceOffset1 + 4u) return 0x2d00u + u * 0x18u + (r - kTxOffset) * 4u;
    return r == kTxFactor ? 0x2ee0u + u * 4u : 0x2f00u + u * 0x10u + (r - kTxCBlend) * 4u;
}

struct Regs {
    uint32_t v[kStateRegs] = {};
    uint32_t& operator[](uint32_t i) { return v[i]; }
    uint32_t& unit(uint32_t u, uint32_t r) { return v[kUnit0 + u * kUnitRegs + r]; }
};

// PP_CNTL, RE_CNTL, RB3D_CNTL
constexpr uint32_t kPpTex0 = 1u << 4, kPpBlend0 = 1u << 12, kPpSpecular = 1u << 21, kPpFog = 1u << 22, kPpAlphaTest = 1u << 23;
constexpr uint32_t kReStipple = 1u << 0, kReScissor = 1u << 1, kRePerspective = 1u << 3;
constexpr uint32_t re_stq_d3d(uint32_t unit) { return 0x10000u << (2u * unit); } // s, t and r of a cube map
constexpr uint32_t kRbBlend = 1u << 0, kRbPlaneMaskEn = 1u << 1, kRbRound = 1u << 3, kRbRop = 1u << 6, kRbStencil = 1u << 7,
                   kRbZ = 1u << 8, kRbSepAlpha = 1u << 16;
// SE_CNTL as on the R100, the fog factor Gouraud shaded too; vertices without the offset of 1/8 (Mesa r200UpdateWindow)
constexpr uint32_t kSeValue = kSeCntlValue | 2u << 24;
// SE_VAP_CNTL: no TCL, at most 9 vertices in flight (as Mesa); SE_VTE_CNTL: x, y and z divided by w, w0 is 1/w, and
// coordinates of NON_POWER2 textures in texels
constexpr uint32_t kVapValue = 9u << 18, kVapTclBypass = 1u << 8, kVteValue = 1u << 8 | 1u << 9 | 1u << 12;
// SE_VTX_FMT_0: x, y, z, w0, both colours packed; SE_VTX_FMT_1: components of the coordinates of a unit
constexpr uint32_t kVtxFmt0Value = 1u << 0 | 1u << 1 | 1u << 11 | 1u << 13;
constexpr uint32_t vtx_coords(uint32_t unit, uint32_t n) { return n << (3u * unit); }
// SE_VF_CNTL: a triangle list, the vertices in the packet, colours in RGBA byte order
constexpr uint32_t kVfTriList = 4u | 3u << 4 | 1u << 6;
// TXFORMAT, TXFORMAT_X
constexpr uint32_t kTxAlphaInMap = 1u << 6, kTxNonPow2 = 1u << 7, kTxLookupDisable = 1u << 27, kTxCubeMap = 1u << 30;
constexpr uint32_t kCoordCube = 1u << 16, kCoordProj = 3u << 16;
// PP_FOG_COLOR: the factor of each vertex in the alpha of its specular colour
constexpr uint32_t kFogSpecAlpha = 3u << 25;

// Packed vertex colour from 0xAARRGGBB: bytes R, G, B, A in memory
constexpr uint32_t rgba(uint32_t argb) { return (argb & 0xff00ff00u) | (argb >> 16 & 0xffu) | (argb & 0xffu) << 16; }

// --- Texture layout ---

// TXFORMAT of a format, 0xff: none (the little-endian table of Mesa)
inline uint32_t tx_format(PipeFmt f) {
    switch (f) {
    case PipeFmt::kB8G8R8A8Unorm: return 6u | kTxAlphaInMap;
    case PipeFmt::kR8G8B8A8Unorm: return 22u | kTxAlphaInMap; // ABGR8888
    case PipeFmt::kB5G6R5Unorm: return 4u;
    case PipeFmt::kB4G4R4A4Unorm: return 5u | kTxAlphaInMap;
    case PipeFmt::kB5G5R5A1Unorm: return 3u | kTxAlphaInMap;
    case PipeFmt::kB2G3R3Unorm: return 2u; // UNVERIFIED: Mesa r200/r200_reg.h:880 RGB332, no Mesa driver samples it
    case PipeFmt::kBc1Unorm: return 12u | kTxAlphaInMap;
    case PipeFmt::kBc2Unorm: return 14u | kTxAlphaInMap;
    case PipeFmt::kBc3Unorm: return 15u | kTxAlphaInMap;
    default: return 0xffu;
    }
}
inline bool sampled_fmt(PipeFmt f) { return tx_format(f) != 0xffu; }

// Byte of a pixel in a depth buffer: tiles of 128 bytes by 16 rows, two of them in 4 KiB, the halves swapped in odd tile
// rows when a row has an even number of tiles (Mesa radeon_fbo.c); pitch in multiples of 128 bytes
inline uint32_t depth_offset(uint32_t x, uint32_t y, uint32_t pitch, uint32_t cpp) {
    const uint32_t tiles = pitch >> 7, b = (y >> 4) * tiles + (cpp == 4 ? x >> 5 : x >> 6);
    const uint32_t half = tiles & 1u ? b & 1u : (b & 1u) ^ (y >> 4 & 1u);
    uint32_t o = (b >> 1) << 12 | half << 11 | (y >> 2 & 3u) << 9;
    if (cpp == 4)
        return o | (x >> 2 & 1u) << 8 | (x >> 3 & 3u) << 6 | (y >> 1 & 1u) << 5 | (x >> 1 & 1u) << 4 | (y & 1u) << 3 | (x & 1u) << 2;
    return o | (x >> 3 & 1u) << 8 | (x >> 4 & 3u) << 6 | (x >> 2 & 1u) << 5 | (y >> 1 & 1u) << 4 | (x >> 1 & 1u) << 3 | (y & 1u) << 2 |
           (x & 1u) << 1;
}

// --- Texture units ---

inline bool texture_ok(const pipe::Texture& t) {
    const bool rect = t.target == PipeTexTarget::kRect;
    return sampled_fmt(t.fmt) && t.driver_layout && (rect || (pow2(t.width) && pow2(t.height)));
}

// TXFORMAT_X LOD_BIAS: two's complement in 1/256, -16 to 16
inline uint32_t tx_lod_bias(const FbDev* dev, float bias) {
    if (bias < -16.0f || bias > 16.0f) note(dev, "texture LOD bias outside of -16 to 16");
    bias = fm::clamp(bias, -16.0f, 4095.0f / 256.0f);
    return (static_cast<uint32_t>(fm::ifloor(bias * 256.0f)) & 0x1fffu) << 19;
}

// The levels of a cube map follow each other in each face; TXOFFSET has the first face, CUBIC_OFFSET_F1 to F5 the others
inline void texture_regs(const FbDev* dev, const pipe::TexBinding& b, uint32_t unit, uint32_t base, Regs& r) {
    const pipe::Texture& t = b.tex;
    const pipe::Sampler& s = b.samp;
    const Layout layout(t, false);
    const bool cube = t.target == PipeTexTarget::kCube, rect = t.target == PipeTexTarget::kRect;
    const bool mip = s.mip != abi::PipeMipFilter::kNone && t.levels > 1u;
    if (cube && !s.cube_faces && (s.min == abi::PipeFilter::kLinear || s.mag == abi::PipeFilter::kLinear)) note(dev, "filter across cube map edges");
    const uint32_t top = t.levels - 1u;
    uint32_t first = t.base_level < top ? t.base_level : top, last = first;
    if (mip) { // no LOD clamps: the range selects the levels
        const uint32_t end = t.max_level < top ? t.max_level : top;
        if (s.min_lod > 0.0f) first += static_cast<uint32_t>(fm::ifloor(fm::min(s.min_lod, 16.0f)));
        first = first < end ? first : end;
        last = t.base_level + static_cast<uint32_t>(fm::ifloor(fm::clamp(s.max_lod, 0.0f, 16.0f) + 0.5f));
        last = last < end ? last : end, last = last > first ? last : first;
    }
    const uint32_t w = Layout::dim(t.width, first), h = Layout::dim(t.height, first);
    const uint32_t lin = tnl::min_filter(s) == abi::PipeFilter::kLinear, aniso = cube || s.max_aniso < 2u ? 0u : log2_floor(s.max_aniso * 2u - 1u);
    const uint32_t mip_lin = s.mip == abi::PipeMipFilter::kLinear;
    const uint32_t min = aniso ? 8u | (mip ? 2u | mip_lin : lin) : mip ? 2u | lin | mip_lin << 2 : lin;
    r.unit(unit, kTxFilter) = static_cast<uint32_t>(s.mag == abi::PipeFilter::kLinear) | min << 1 | (aniso < 4u ? aniso : 4u) << 5 |
                              (last - first) << 16 | tx_wrap(dev, s, t.target == PipeTexTarget::k1D);
    const uint32_t lw = log2_floor(w), lh = log2_floor(h);
    r.unit(unit, kTxFormat) = tx_format(t.fmt) | lw << 8 | lh << 12 | (rect ? kTxNonPow2 : 0u) | (cube ? lw << 16 | lh << 20 | kTxCubeMap : 0u) | unit << 24;
    r.unit(unit, kTxFormatX) = (cube ? kCoordCube : kCoordProj) | (mip ? tx_lod_bias(dev, s.lod_bias) : 0u);
    const uint32_t at = base + static_cast<uint32_t>(t.mem.vram) + layout.offset(first), face = layout.offset(t.levels);
    r.unit(unit, kTxOffset) = at;
    for (uint32_t i = 0; i < 5; ++i) r.unit(unit, kTxFaceOffset1 + i) = cube ? at + (i + 1u) * face : 0u;
    r.unit(unit, kTxFaces) = cube ? (lw | lh << 4) * 0x01010101u : 0u;
    r.unit(unit, kTxSize) = (w - 1u) | (h - 1u) << 16;
    r.unit(unit, kTxPitch) = rect ? layout.pitch(first) - 32u : 0u;
    float border[4];
    pipe::fmt_border(t.fmt, s.border, border);
    r.unit(unit, kTxBorder) = pack_constant(border);
}

// --- Combiners ---

// TXCBLEND and TXABLEND: A * B + C, A * (1 - C) + B * C or the dot product of A and B; the arguments zero, diffuse colour,
// constant and the registers R0 to R5 (colour, its alpha one above; in TXABLEND alpha), each one complemented, biased by
// -0.5, doubled or negated
constexpr uint32_t kArgDiffuse = 4, kArgFactor = 8, kArgR0 = 10;
constexpr uint32_t kComp = 1u << 16, kBias = 1u << 17, kScale = 1u << 18, kNeg = 1u << 19; // of A; B and C 4 and 8 bits up
enum : uint32_t { kOpMadd = 0, kOpLerp = 3u << 28, kOpDot3 = 4u << 28 };
// TXCBLEND2 and TXABLEND2
constexpr uint32_t kClamp01 = 1u << 12, kDotAlpha = 1u << 20;
constexpr uint32_t out_reg(uint32_t r) { return (r + 1u) << 16; }

inline uint32_t env_args(uint32_t op) {
    switch (static_cast<PipeEnvOp>(op)) {
    case PipeEnvOp::kReplace: return 1;
    case PipeEnvOp::kInterpolate: return 3;
    default: return 2;
    }
}

// Units whose textures a stage reads
inline uint32_t env_reads(const abi::PipeTexEnv& e, uint32_t unit) {
    uint32_t m = 0;
    auto add = [&](uint32_t s) {
        if (s == static_cast<uint32_t>(PipeEnvSrc::kTexture)) m |= 1u << unit;
        else if (s >= static_cast<uint32_t>(PipeEnvSrc::kTexture0)) m |= 1u << (s - static_cast<uint32_t>(PipeEnvSrc::kTexture0));
    };
    const bool dot_a = static_cast<PipeEnvOp>(e.op_rgb) == PipeEnvOp::kDot3Rgba;
    for (uint32_t i = 0; i < env_args(e.op_rgb); ++i) add(e.src_rgb[i]);
    for (uint32_t i = 0; i < env_args(e.op_a) && !dot_a; ++i) add(e.src_a[i]);
    return m & ((1u << kUnits) - 1u);
}

struct Env {
    const abi::PipeTexEnv& e;
    uint32_t unit, prev; // prev: the argument of the previous stage's result

    uint32_t arg(bool alpha, uint32_t i, uint32_t slot) const {
        const uint32_t s = alpha ? e.src_a[i] : e.src_rgb[i], operand = alpha ? e.operand_a[i] : e.operand_rgb[i];
        const auto src = static_cast<PipeEnvSrc>(s);
        uint32_t code = src == PipeEnvSrc::kConstant ? kArgFactor : src == PipeEnvSrc::kPrimary ? kArgDiffuse : src == PipeEnvSrc::kPrevious ? prev : kArgR0 + 2u * unit;
        if (src >= PipeEnvSrc::kTexture0) code = kArgR0 + 2u * (s - static_cast<uint32_t>(PipeEnvSrc::kTexture0));
        if (!alpha && operand >= static_cast<uint32_t>(PipeEnvOperand::kAlpha)) ++code;
        return code << (5u * slot) | (operand & 1u ? kComp << (4u * slot) : 0u);
    }
    uint32_t combine(bool alpha) const {
        auto a = [&](uint32_t i, uint32_t slot) { return arg(alpha, i, slot); };
        switch (static_cast<PipeEnvOp>(alpha ? e.op_a : e.op_rgb)) {
        case PipeEnvOp::kModulate: return a(0, 0) | a(1, 1);
        case PipeEnvOp::kAdd: return a(0, 0) | kComp << 4 | a(1, 2); // B: one
        case PipeEnvOp::kAddSigned: return a(0, 0) | kComp << 4 | a(1, 2) | kBias << 8;
        case PipeEnvOp::kSubtract: return a(0, 0) | kComp << 4 | a(1, 2) | kNeg << 8;
        case PipeEnvOp::kInterpolate: return kOpLerp | a(0, 1) | a(1, 0) | a(2, 2);
        case PipeEnvOp::kDot3Rgb:
        case PipeEnvOp::kDot3Rgba: return kOpDot3 | a(0, 0) | a(1, 1) | (kBias | kScale) * (1u | 1u << 4); // 4 (a - 0.5)(b - 0.5)
        default: return a(0, 2);
        }
    }
};

// One stage of each unit with a texture, in turn. The textures land in the register of their unit, results in the
// lowest one no later stage reads a texture from: the last stage in R0, which is drawn (as Mesa r200UpdateAllTexEnv).
// Without units the diffuse colour passes.
inline void combiner_regs(const FbDev* dev, const pipe::State& st, uint32_t units, Regs& r) {
    uint32_t out[kUnits] = {}, busy = 0, slot = 0, prev = kArgDiffuse;
    for (uint32_t u = kUnits; u-- > 0;) {
        if (!(units >> u & 1u)) continue;
        const uint32_t free = ~busy & ((1u << kUnits) - 1u);
        if (!free) note(dev, "texture environment registers");
        out[u] = free ? static_cast<uint32_t>(__builtin_ctz(free)) : 0u;
        busy |= env_reads(st.ff->unit[u].env, u);
    }
    for (uint32_t u = 0; u < kUnits; ++u) {
        if (!(units >> u & 1u)) continue;
        const abi::PipeTexEnv& e = st.ff->unit[u].env;
        const Env env{e, u, prev};
        const bool dot_a = static_cast<PipeEnvOp>(e.op_rgb) == PipeEnvOp::kDot3Rgba;
        r[kPpCntl] |= kPpTex0 << u | kPpBlend0 << slot;
        r.unit(u, kTxFactor) = pack_constant(e.constant);
        r.unit(slot, kTxCBlend) = env.combine(false), r.unit(slot, kTxABlend) = env.combine(true);
        r.unit(slot, kTxCBlend2) = u | e.shift_rgb << 8 | kClamp01 | out_reg(out[u]);
        r.unit(slot, kTxABlend2) = u | (dot_a ? e.shift_rgb : e.shift_a) << 8 | kClamp01 | out_reg(out[u]) | (dot_a ? kDotAlpha : 0u);
        prev = kArgR0 + 2u * out[u], ++slot;
    }
    if (slot) return;
    r[kPpCntl] |= kPpBlend0;
    r.unit(0, kTxCBlend) = kArgDiffuse << 10, r.unit(0, kTxABlend) = kArgDiffuse << 10;
    r.unit(0, kTxCBlend2) = r.unit(0, kTxABlend2) = kClamp01 | out_reg(0);
}

// --- Fragments and targets ---

// COLOR_FORMAT, 0: none
inline uint32_t color_format(PipeFmt f) {
    switch (f) {
    case PipeFmt::kB8G8R8A8Unorm: return 6u << 10;
    case PipeFmt::kB5G6R5Unorm: return 4u << 10;
    case PipeFmt::kB5G5R5A1Unorm: return 3u << 10;
    case PipeFmt::kB4G4R4A4Unorm: return 15u << 10;
    default: return 0u;
    }
}

// RB3D_CBLENDCNTL and RB3D_ABLENDCNTL: the factors 32 + the order of OpenGL, then the constant ones; minimum and maximum
// take one for both (Mesa r200_set_blend_state)
constexpr uint32_t kBlendDefault = 33u << 16 | 32u << 24;
inline uint32_t blend_cntl(const FbDev* dev, abi::PipeBlendEq eq, abi::PipeBlendFactor src, abi::PipeBlendFactor dst) {
    using F = abi::PipeBlendFactor;
    auto factor = [dev](F f, bool to) -> uint32_t {
        const auto i = static_cast<uint32_t>(f);
        if (i <= static_cast<uint32_t>(F::kOneMinusDstAlpha)) return 32u + i;
        if (i <= static_cast<uint32_t>(F::kOneMinusConstAlpha)) return 43u + i - static_cast<uint32_t>(F::kConstColor);
        if (f == F::kSrcAlphaSaturate && !to) return 42u;
        return note(dev, "blend factor"), to ? 32u : 33u;
    };
    constexpr uint8_t kFcn[5] = {0, 2, 6, 4, 5}; // add, subtract, reverse subtract, minimum, maximum, all clamped
    const auto e = static_cast<uint32_t>(eq);
    if (e > 4u) return note(dev, "blend equation"), kBlendDefault;
    if (e >= 3u) return uint32_t{kFcn[e]} << 12 | 33u << 16 | 33u << 24;
    return uint32_t{kFcn[e]} << 12 | factor(src, false) << 16 | factor(dst, true) << 24;
}

inline void stencil_regs(const FbDev* dev, const pipe::State& st, Regs& r) {
    const pipe::Stencil &s = st.ds.front, &b = st.ds.back;
    if (s.func != b.func || s.fail != b.fail || s.zfail != b.zfail || s.zpass != b.zpass || s.ref != b.ref || s.mask != b.mask ||
        s.writemask != b.writemask)
        note(dev, "two-sided stencil");
    auto op = [](abi::PipeStencilOp o) { return static_cast<uint32_t>(o) & 7u; };
    r[kRbStencilRef] = s.ref | uint32_t{s.mask} << 16 | uint32_t{s.writemask} << 24;
    r[kRbZsCntl] |= compare(s.func) << 12 | op(s.fail) << 16 | op(s.zpass) << 20 | op(s.zfail) << 24;
}

// Blending, colour mask, tests and fog, without the formats and addresses of the colour target
inline void fragment_regs(const FbDev* dev, const pipe::State& st, Regs& r) {
    const pipe::Blend& b = st.blend[0];
    const bool color = st.ncolor && st.color[0].valid(), z24 = st.zs.fmt == PipeFmt::kZ24UnormS8Uint;
    r[kRbBlendCntl] = r[kRbCBlend] = r[kRbABlend] = kBlendDefault;
    r[kRbBlendColor] = pack_constant(st.blend_color);
    r[kRbRopCntl] = 12u << 8;
    if (color && b.logic) {
        r[kRbCntl] |= kRbRop, r[kRbRopCntl] = logic_rop(b.logic_op) << 8;
    } else if (color && b.enable) {
        r[kRbCntl] |= kRbBlend | kRbSepAlpha;
        r[kRbCBlend] = blend_cntl(dev, b.eq_rgb, b.src_rgb, b.dst_rgb), r[kRbABlend] = blend_cntl(dev, b.eq_a, b.src_a, b.dst_a);
    }
    r[kRbPlaneMask] = color ? plane_mask(st.color[0].fmt, b.color_mask) : 0u;
    r[kRbZsCntl] = (z24 ? kZs24 : 0u) | kCmpAlways << 4 | kCmpAlways << 12;
    r[kRbStencilRef] = 0xffff0000u;
    if (st.zs.valid() && st.ds.depth_test) {
        r[kRbCntl] |= kRbZ;
        r[kRbZsCntl] = (z24 ? kZs24 : 0u) | compare(st.ds.depth_func) << 4 | kCmpAlways << 12 | (st.ds.depth_write ? kZsZWrite : 0u);
    }
    if (z24 && st.ds.stencil) {
        r[kRbCntl] |= kRbStencil, r[kRbZsCntl] &= ~(7u << 12);
        stencil_regs(dev, st, r);
    }
    const pipe::Fixed& ff = *st.ff;
    r[kPpMisc] = unorm8(ff.alpha_ref) | compare(ff.alpha_func) << 8;
    if (ff.alpha_func != abi::PipeCompare::kAlways) r[kPpCntl] |= kPpAlphaTest;
    r[kPpFogColor] = kFogSpecAlpha;
    if (ff.fog != abi::PipeFog::kOff) r[kPpCntl] |= kPpFog, r[kPpFogColor] |= pack_constant(ff.fog_color) & 0xffffffu;
    if (pipe::color_sum(ff)) r[kPpCntl] |= kPpSpecular;
}

} // namespace fb::radeon::r200
