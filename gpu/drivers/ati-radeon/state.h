// Fixed-function state of the pipe commands as ATI Radeon R100 register values
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/shader/fmath.h"
#include "drivers/common/tnl.h"
#include "drivers/fb_drv.h"

namespace fb::radeon {

namespace pipe = gpu::pipe;
namespace fm = gpu::fmath;
using abi::PipeEnvOp;
using abi::PipeEnvOperand;
using abi::PipeEnvSrc;
using abi::PipeFmt;
using abi::PipeTexTarget;

constexpr uint32_t kUnits = 3, kMaxDim = 2048;

// Registers of the 3D state, in the order they are sent; those of a texture unit kUnitRegs apart
enum RegId : uint32_t {
    kPpCntl, kPpMisc, kPpFogColor, kRbBlendCntl, kRbDepthOffset, kRbDepthPitch, kRbZsCntl, kRbCntl, kRbColorOffset, kReWidthHeight,
    kRbColorPitch, kSeCntl, kSeCoordFmt, kRbStencilRef, kRbRopCntl, kRbPlaneMask, kSeCntlStatus, kReTopLeft, kReMisc, kUnit0,
};
enum UnitRegId : uint32_t {
    kTxFilter, kTxFormat, kTxOffset, kTxColorBlend, kTxAlphaBlend, kTxFactor, kTxSize, kTxPitch, kTxBorder, kTxFaces, kTxFaceOffset0,
    kUnitRegs = kTxFaceOffset0 + 5,
};
constexpr uint32_t kStateRegs = kUnit0 + kUnits * kUnitRegs;

constexpr uint32_t reg_addr(uint32_t i) {
    constexpr uint16_t kAddr[kUnit0] = {0x1c38, 0x1c14, 0x1c18, 0x1c20, 0x1c24, 0x1c28, 0x1c2c, 0x1c3c, 0x1c40, 0x1c44,
                                        0x1c48, 0x1c4c, 0x1c50, 0x1d7c, 0x1d80, 0x1d84, 0x2140, 0x26c0, 0x26c4};
    if (i < kUnit0) return kAddr[i];
    const uint32_t u = (i - kUnit0) / kUnitRegs, r = (i - kUnit0) % kUnitRegs;
    constexpr uint16_t kFaceOffsets[kUnits] = {0x1dd0, 0x1e00, 0x1e14};
    if (r <= kTxFactor) return 0x1c54u + u * 24u + r * 4u;
    if (r <= kTxPitch) return 0x1d04u + u * 8u + (r - kTxSize) * 4u;
    if (r == kTxBorder) return 0x1d40u + u * 4u;
    return r == kTxFaces ? 0x1d24u + u * 4u : kFaceOffsets[u] + (r - kTxFaceOffset0) * 4u;
}

struct Regs {
    uint32_t v[kStateRegs] = {};
    uint32_t& operator[](uint32_t i) { return v[i]; }
    uint32_t& unit(uint32_t u, uint32_t r) { return v[kUnit0 + u * kUnitRegs + r]; }
};

// PP_CNTL, RB3D_CNTL, RB3D_ZSTENCILCNTL
constexpr uint32_t kPpStipple = 1u << 0, kPpScissor = 1u << 1, kPpTex0 = 1u << 4, kPpBlend0 = 1u << 12, kPpSpecular = 1u << 21,
                   kPpFog = 1u << 22, kPpAlphaTest = 1u << 23;
constexpr uint32_t kRbBlend = 1u << 0, kRbPlaneMaskEn = 1u << 1, kRbRound = 1u << 3, kRbRop = 1u << 6, kRbStencil = 1u << 7, kRbZ = 1u << 8,
                   kRbZBlock16 = 1u << 15;
constexpr uint32_t kZs24 = 2, kZsZWrite = 1u << 30, kCmpAlways = 7;
// SE_CNTL: both faces, Gouraud, OpenGL pixel centres, coordinates cut to 1/8 pixel; kSubpixel centres that
constexpr uint32_t kSeCntlValue = 1u | 3u << 1 | 3u << 3 | 3u << 6 | 2u << 8 | 2u << 10 | 2u << 12 | 2u << 14 | 1u << 27 | 1u << 30;
constexpr float kSubpixel = 0.125f;
// SE_COORD_FMT: x, y and z are divided by w already, Q1 is the q of unit 1
constexpr uint32_t kSeCoordValue = 1u << 0 | 1u << 1 | 1u << 26, kSeTexels0 = 1u << 8;
constexpr uint32_t kSeBypass = 1u << 8; // SE_CNTL_STATUS: no transform in hardware
// SE_VTX_FMT
constexpr uint32_t kVtxBase = 0x80000049u; // x, y, z, w0, packed colour and specular colour
constexpr uint32_t vtx_st(uint32_t unit) { return unit == 2 ? 0x400u : 0x80u << unit; }
constexpr uint32_t vtx_q(uint32_t unit) { return unit == 2 ? 0x800u : unit ? 0x200u : 0x4000u; }

inline void note(const FbDev* dev, const char* mode) {
    if (dev->mode_missing) dev->mode_missing(dev, mode);
}
inline uint32_t unorm8(float v) { return static_cast<uint32_t>(static_cast<int32_t>(fm::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f)); }
inline uint32_t pack_constant(const float* c) {
    return unorm8(c[3]) << 24 | unorm8(c[0]) << 16 | unorm8(c[1]) << 8 | unorm8(c[2]);
}
inline uint32_t log2_floor(uint32_t v) { return 31u - static_cast<uint32_t>(__builtin_clz(v | 1u)); }
inline bool pow2(uint32_t v) { return !(v & (v - 1u)); }

inline uint32_t compare(abi::PipeCompare f) {
    constexpr uint8_t kFunc[8] = {0, 1, 3, 2, 5, 6, 4, kCmpAlways};
    return kFunc[static_cast<uint32_t>(f) & 7u];
}

// --- Texture layout ---

// TXFORMAT of a format, 0xff: none
inline uint32_t tx_format(PipeFmt f) {
    constexpr uint32_t kAlphaInMap = 1u << 6;
    switch (f) {
    case PipeFmt::kB8G8R8A8Unorm: return 6u | kAlphaInMap;
    case PipeFmt::kB5G6R5Unorm: return 4u; // alpha reads one
    case PipeFmt::kB4G4R4A4Unorm: return 5u | kAlphaInMap;
    case PipeFmt::kB5G5R5A1Unorm: return 3u | kAlphaInMap;
    case PipeFmt::kBc1Unorm: return 12u | kAlphaInMap;
    case PipeFmt::kBc2Unorm: return 14u | kAlphaInMap;
    case PipeFmt::kBc3Unorm: return 15u | kAlphaInMap;
    default: return 0xffu;
    }
}
inline bool sampled_fmt(PipeFmt f) { return tx_format(f) != 0xffu; }

// Depth buffers of the R100 and RV200 are always tiled: 16 rows high, four of 1 KiB interleaved
constexpr uint32_t kTileRows = 16, kTileAlign = 4096;

// Byte of a pixel in such a buffer
inline uint32_t depth_offset(uint32_t x, uint32_t y, uint32_t pitch, uint32_t cpp) {
    if (cpp == 4) {
        const uint32_t tile = (y >> 4) * (pitch >> 6) + (x >> 4);
        return (x & 7u) << 2 | (y & 3u) << 5 | ((x & 16u) >> 2 ^ (y & 4u)) << 5 | (tile & 3u) << 8 | (y & 8u) << 7 |
               ((x & 8u) << 1 ^ (y & 16u)) << 7 | (tile & ~3u) << 10;
    }
    const uint32_t tile = (y >> 4) * (pitch >> 6) + (x >> 5);
    return (x & 7u) << 1 | (y & 7u) << 4 | (x & 8u) << 4 | (tile & 3u) << 8 | (y & 8u) << 7 | ((x & 16u) ^ (y & 16u)) << 7 |
           (tile & ~3u) << 10;
}
inline uint32_t depth_size(uint32_t pitch, uint32_t h) {
    return (pitch * ((h + kTileRows - 1u) & ~(kTileRows - 1u)) + kTileAlign - 1u) & ~(kTileAlign - 1u);
}

// Levels of a face follow each other, then the next face. Textures of other sizes than powers of two have one level.
struct Layout {
    PipeFmt fmt;
    uint32_t width, height;
    bool tiled, wide; // wide: rows as PP_TEX_PITCH and the render targets have them
    Layout(const pipe::Texture& t, bool tiled_depth)
        : fmt(t.fmt), width(t.width), height(t.height), tiled(tiled_depth && pipe::fmt_info(t.fmt).kind == pipe::kDepth),
          wide(t.target == PipeTexTarget::kRect || !pow2(t.width) || pipe::fmt_info(t.fmt).kind == pipe::kDepth) {}

    static uint32_t dim(uint32_t d, uint32_t l) { return d >> l ? d >> l : 1u; }
    uint32_t block() const { return pipe::fmt_info(fmt).compressed ? 4u : 1u; }
    uint32_t pitch(uint32_t l) const {
        const uint32_t row = (dim(width, l) + block() - 1u) / block() * pipe::fmt_info(fmt).bytes, a = wide ? 63u : 31u;
        return (row + a) & ~a;
    }
    uint32_t rows(uint32_t l) const { return (dim(height, l) + block() - 1u) / block(); }
    uint32_t size(uint32_t l) const { return tiled ? depth_size(pitch(l), rows(l)) : pitch(l) * rows(l); }
    uint32_t offset(uint32_t l) const {
        uint32_t o = 0;
        for (uint32_t i = 0; i < l; ++i) o += size(i);
        return o;
    }
};

// --- Texture units ---

// Coordinates of a rectangle are texels
inline bool texel_coords(const pipe::TexBinding& b) { return b.tex.target == PipeTexTarget::kRect; }

inline bool texture_ok(const pipe::Texture& t) {
    const bool rect = t.target == PipeTexTarget::kRect;
    return sampled_fmt(t.fmt) && t.driver_layout && (rect || (pow2(t.width) && pow2(t.height)));
}

inline uint32_t tx_wrap(const FbDev* dev, const pipe::Sampler& s, bool one_d) {
    uint32_t r = 0;
    bool zero = false, border = false; // GL_CLAMP mixes the border colour half way, the other mode takes it whole
    for (uint32_t i = 0; i < (one_d ? 1u : 2u); ++i) {
        constexpr uint8_t kMode[6] = {0, 1, 2, 6, 3, 6};
        const abi::PipeWrap w = s.wrap[i];
        r |= uint32_t{kMode[static_cast<uint32_t>(w) % 6u]} << (23u + 4u * i);
        zero |= w == abi::PipeWrap::kClamp, border |= w == abi::PipeWrap::kClampToBorder;
    }
    if (zero && border) note(dev, "GL_CLAMP with clamp to border");
    return border ? r | 1u << 31 : r;
}

inline uint32_t tx_lod_bias(const FbDev* dev, float bias) { // -1 to 4, in steps of their own below 0
    if (bias < -1.0f || bias > 4.0f) note(dev, "texture LOD bias outside of -1 to 4");
    bias = fm::clamp(bias, -1.0f, 4.0f);
    return static_cast<uint32_t>(fm::ifloor(bias * (bias < 0.0f ? 127.5f : 31.875f))) & 255u;
}

inline void texture_regs(const FbDev* dev, const pipe::TexBinding& b, uint32_t unit, uint32_t base, Regs& r) {
    const pipe::Texture& t = b.tex;
    const pipe::Sampler& s = b.samp;
    const Layout layout(t, false);
    const bool cube = t.target == PipeTexTarget::kCube, mip = s.mip != abi::PipeMipFilter::kNone && t.levels > 1u && !cube;
    if (cube && t.levels > 1u && s.mip != abi::PipeMipFilter::kNone) note(dev, "cube map levels");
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
                              (mip ? tx_lod_bias(dev, s.lod_bias) << 8 : 0u) | (last - first) << 16 |
                              tx_wrap(dev, s, t.target == PipeTexTarget::k1D);
    const uint32_t lw = log2_floor(w), lh = log2_floor(h);
    constexpr uint32_t kNonPow2 = 1u << 7, kCubeMap = 1u << 30, kPerspective = 1u << 31;
    r.unit(unit, kTxFormat) = tx_format(t.fmt) | lw << 8 | lh << 12 | (texel_coords(b) ? kNonPow2 : 0u) |
                              (cube ? lw << 16 | lh << 20 | kCubeMap : 0u) | unit << 24 | kPerspective;
    const uint32_t at = base + static_cast<uint32_t>(t.mem.vram) + layout.offset(first), face = layout.offset(t.levels);
    r.unit(unit, kTxOffset) = cube ? at + 5u * face : at;
    r.unit(unit, kTxFaces) = cube ? (lw | lh << 4) * 0x01010101u : 0u;
    for (uint32_t i = 0; i < 5; ++i) r.unit(unit, kTxFaceOffset0 + i) = cube ? at + i * face : 0u;
    r.unit(unit, kTxSize) = (w - 1u) | (h - 1u) << 16;
    r.unit(unit, kTxPitch) = texel_coords(b) ? layout.pitch(first) - 32u : 0u;
    r.unit(unit, kTxBorder) = pack_constant(s.border);
}

// TXCBLEND and TXABLEND: A * B + C in the first three modes, with C taken away in the second and 0.5 in the third
enum : uint32_t { kOpAdd = 0, kOpSubtract = 1u << 18, kOpAddSigned = 2u << 18, kOpBlend = 3u << 18, kOpDot3 = 4u << 18 };
constexpr uint32_t kTxClamp = 1u << 23, kTxInvA = 1u << 15, kTxOwnAlpha = 1u << 12; // own: not that of the dot product
constexpr uint32_t kTxColorPrimary = 4u << 10, kTxColorPrevious = 2u << 10, kTxAlphaPrimary = 2u << 8, kTxAlphaPrevious = 1u << 8;

struct Env {
    const abi::PipeTexEnv& e;
    uint32_t unit;

    // Argument i as colour or alpha source in slot 0 to 2 (A to C)
    uint32_t arg(bool alpha, uint32_t i, uint32_t slot) const {
        const uint32_t s = alpha ? e.src_a[i] : e.src_rgb[i], operand = alpha ? e.operand_a[i] : e.operand_rgb[i];
        const auto src = static_cast<PipeEnvSrc>(s);
        const uint32_t tex = src >= PipeEnvSrc::kTexture0 ? s - static_cast<uint32_t>(PipeEnvSrc::kTexture0) : unit;
        const bool first = src == PipeEnvSrc::kPrimary || (src == PipeEnvSrc::kPrevious && !unit);
        uint32_t code = src == PipeEnvSrc::kConstant ? 4u : first ? 2u : src == PipeEnvSrc::kPrevious ? 1u : 5u + (tex < kUnits ? tex : unit);
        if (!alpha) code = code * 2u | (operand >= static_cast<uint32_t>(PipeEnvOperand::kAlpha) ? 1u : 0u);
        return code << (alpha ? 4u : 5u) * slot | (operand & 1u) << (15u + slot);
    }
    uint32_t combine(bool alpha) const {
        auto a = [&](uint32_t i, uint32_t slot) { return arg(alpha, i, slot); };
        const uint32_t scale = (alpha ? e.shift_a : e.shift_rgb) << 21;
        switch (static_cast<PipeEnvOp>(alpha ? e.op_a : e.op_rgb)) {
        case PipeEnvOp::kModulate: return a(0, 0) | a(1, 1) | scale;
        case PipeEnvOp::kAdd: return a(0, 1) | kTxInvA | a(1, 2) | scale;
        case PipeEnvOp::kAddSigned: return a(0, 1) | kTxInvA | a(1, 2) | kOpAddSigned | scale;
        case PipeEnvOp::kSubtract: return a(0, 1) | kTxInvA | a(1, 2) | kOpSubtract | scale;
        case PipeEnvOp::kInterpolate: return a(0, 1) | a(1, 0) | a(2, 2) | kOpBlend | scale; // B * C + A * (1 - C)
        case PipeEnvOp::kDot3Rgb:
        case PipeEnvOp::kDot3Rgba: return a(0, 0) | a(1, 1) | kOpDot3 | 2u << 21;
        default: return a(0, 2) | scale;
        }
    }
};

// The combiners up to the last used unit; those without a texture pass the colour on
inline void combiner_regs(const FbDev* dev, const pipe::State& st, uint32_t units, Regs& r) {
    const uint32_t n = units ? log2_floor(units) + 1u : 1u;
    for (uint32_t u = 0; u < n; ++u) {
        r[kPpCntl] |= kPpBlend0 << u;
        if (!(units >> u & 1u)) {
            r.unit(u, kTxColorBlend) = kTxClamp | (u ? kTxColorPrevious : kTxColorPrimary);
            r.unit(u, kTxAlphaBlend) = kTxClamp | (u ? kTxAlphaPrevious : kTxAlphaPrimary);
            continue;
        }
        const abi::PipeTexEnv& e = st.ff->unit[u].env;
        const Env env{e, u};
        const auto op = static_cast<PipeEnvOp>(e.op_rgb);
        const bool dot = op == PipeEnvOp::kDot3Rgb || op == PipeEnvOp::kDot3Rgba;
        if (dot && e.shift_rgb) note(dev, "scale of a dot product");
        r[kPpCntl] |= kPpTex0 << u;
        r.unit(u, kTxFactor) = pack_constant(e.constant);
        r.unit(u, kTxColorBlend) = kTxClamp | env.combine(false);
        r.unit(u, kTxAlphaBlend) = kTxClamp | (op == PipeEnvOp::kDot3Rgba ? 2u << 21 : env.combine(true) | (dot ? kTxOwnAlpha : 0u));
    }
}

// --- Fragments and targets ---

// COLOR_FORMAT, 0: none
inline uint32_t color_format(PipeFmt f) {
    return f == PipeFmt::kB8G8R8A8Unorm ? 6u << 10 : f == PipeFmt::kB5G6R5Unorm ? 4u << 10 : 0u;
}

// Bits of a pixel the colour mask (bit 0 red) lets through
inline uint32_t plane_mask(PipeFmt f, uint32_t m) {
    const bool r = m & 1u, g = m & 2u, b = m & 4u, a = m & 8u;
    if (f == PipeFmt::kB5G6R5Unorm) {
        const uint32_t p = (r ? 0xf800u : 0u) | (g ? 0x7e0u : 0u) | (b ? 0x1fu : 0u);
        return p | p << 16;
    }
    return (r ? 0xff0000u : 0u) | (g ? 0xff00u : 0u) | (b ? 0xffu : 0u) | (a ? 0xff000000u : 0u);
}

// RB3D_BLENDCNTL
inline uint32_t blend_cntl(const FbDev* dev, const pipe::Blend& b) {
    using F = abi::PipeBlendFactor;
    auto factor = [dev](F f, bool dst) -> uint32_t { // 32 + the order of OpenGL
        const auto i = static_cast<uint32_t>(f);
        if (i <= static_cast<uint32_t>(F::kOneMinusDstAlpha)) return 32u + i;
        if (f == F::kSrcAlphaSaturate && !dst) return 42u;
        return note(dev, "blend factor"), 33u;
    };
    uint32_t fcn = 0;
    if (b.eq_rgb == abi::PipeBlendEq::kSubtract) fcn = 2;
    else if (b.eq_rgb != abi::PipeBlendEq::kAdd) note(dev, "blend equation");
    if (b.src_a != b.src_rgb || b.dst_a != b.dst_rgb || b.eq_a != b.eq_rgb) note(dev, "separate alpha blending");
    return fcn << 12 | factor(b.src_rgb, false) << 16 | factor(b.dst_rgb, true) << 24;
}

// Operations of RB3D_ZSTENCILCNTL are in the order of the pipe. The first chip has them wrong: decrementing always wraps,
// incrementing never does.
inline uint32_t stencil_op(const FbDev* dev, abi::PipeStencilOp op, bool r100) {
    using Op = abi::PipeStencilOp;
    if (!r100) return static_cast<uint32_t>(op) & 7u;
    if (op == Op::kDecrSat || op == Op::kIncrWrap) note(dev, "stencil operation");
    if (op == Op::kDecrWrap) op = Op::kDecrSat;
    if (op == Op::kIncrWrap) op = Op::kIncrSat;
    return static_cast<uint32_t>(op) & 7u;
}

inline void stencil_regs(const FbDev* dev, const pipe::State& st, bool r100, Regs& r) {
    const pipe::Stencil &s = st.ds.front, &b = st.ds.back;
    if (s.func != b.func || s.fail != b.fail || s.zfail != b.zfail || s.zpass != b.zpass || s.ref != b.ref || s.mask != b.mask ||
        s.writemask != b.writemask)
        note(dev, "two-sided stencil");
    r[kRbStencilRef] = s.ref | uint32_t{s.mask} << 16 | uint32_t{s.writemask} << 24;
    r[kRbZsCntl] |= compare(s.func) << 12 | stencil_op(dev, s.fail, r100) << 16 | stencil_op(dev, s.zpass, r100) << 20 |
                    stencil_op(dev, s.zfail, r100) << 24;
}

// Blending, colour mask, tests and fog, without the formats and addresses of the colour target
inline void fragment_regs(const FbDev* dev, const pipe::State& st, bool r100, Regs& r) {
    const pipe::Blend& b = st.blend[0];
    const bool color = st.ncolor && st.color[0].valid(), z24 = st.zs.fmt == PipeFmt::kZ24UnormS8Uint;
    r[kRbBlendCntl] = 33u << 16 | 32u << 24;
    r[kRbRopCntl] = 12u << 8;
    if (color && b.logic) {
        constexpr uint8_t kRop[16] = {0, 8, 4, 12, 2, 10, 6, 14, 1, 9, 5, 13, 3, 11, 7, 15};
        r[kRbCntl] |= kRbRop, r[kRbRopCntl] = uint32_t{kRop[static_cast<uint32_t>(b.logic_op) & 15u]} << 8;
    } else if (color && b.enable) {
        r[kRbCntl] |= kRbBlend, r[kRbBlendCntl] = blend_cntl(dev, b);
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
        stencil_regs(dev, st, r100, r);
    }
    const pipe::Fixed& ff = *st.ff;
    constexpr uint32_t kRightHandCubes = 1u << 24;
    r[kPpMisc] = unorm8(ff.alpha_ref) | compare(ff.alpha_func) << 8 | kRightHandCubes;
    if (ff.alpha_func != abi::PipeCompare::kAlways) r[kPpCntl] |= kPpAlphaTest;
    if (ff.fog != abi::PipeFog::kOff) r[kPpCntl] |= kPpFog, r[kPpFogColor] = pack_constant(ff.fog_color) & 0xffffffu;
    if (pipe::color_sum(ff)) r[kPpCntl] |= kPpSpecular;
}

// Rows of the polygon stipple by y of the target modulo 32, leftmost pixel in the top bit
inline void stipple_rows(const pipe::State& st, uint32_t h, uint32_t* rows) {
    const pipe::CoordRows cr = pipe::coord_rows(st.rs.flags, st.rs.coord_row, h);
    for (uint32_t y = 0; y < 32; ++y)
        rows[y] = st.rs.poly_stipple[static_cast<uint32_t>(fm::ifloor(cr.scale * (static_cast<float>(y) + 0.5f) + cr.offset)) & 31u];
}

} // namespace fb::radeon
