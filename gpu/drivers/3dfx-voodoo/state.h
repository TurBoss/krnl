// Register values of the 3D engine of 3dfx Voodoo Graphics, Voodoo2, Banshee, Voodoo3 and VSA-100 for a pipe state:
// combine units, textures, blending, depth, stencil and fog
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/pipe.h"
#include "drivers/common/fixed_util.h"
#include "drivers/common/tnl.h"
#include "drivers/3dfx-voodoo/regs.h"

namespace fb::voodoo {

namespace pipe = gpu::pipe;
using abi::PipeBlendEq;
using abi::PipeBlendFactor;
using abi::PipeEnvOp;
using abi::PipeEnvOperand;
using abi::PipeEnvSrc;
using abi::PipeFmt;
using fixed::clip_rect;
using fixed::note;

// --- textures: the levels of one texture are addressed from texBaseAddr, which points at the 256x256 level also with
// tBig (Glide 3 _grMipMapOffset); smaller levels follow it, larger ones precede it ---

inline constexpr uint32_t kMaxAspect = 3; // 8:1

struct TexLayout {
    uint32_t large = 0;  // log2 of the larger dimension of level 0 as stored
    uint32_t aspect = 0; // log2 of the ratio of the dimensions as stored, at most kMaxAspect
    bool s_wider = true;
    uint32_t cpp = 2;
    int64_t base = 0;    // of texBaseAddr from the start of the texture, a multiple of 16
    uint64_t size = 0;   // bytes
    bool big = false;    // VSA-100 tBig: level 0 larger than 256
};

inline uint64_t level_texels(uint32_t l, uint32_t aspect) { return (uint64_t{1} << l) << (l > aspect ? l - aspect : 0u); }
// Texels between the 256x256 level and level l (log2 of its larger dimension), negative for larger levels
inline int64_t level_offset(uint32_t l, uint32_t aspect) {
    int64_t off = 0;
    if (l <= 8)
        for (uint32_t i = l + 1; i <= 8; ++i) off += static_cast<int64_t>(level_texels(i, aspect));
    else
        for (uint32_t i = 9; i <= l; ++i) off -= static_cast<int64_t>(level_texels(i, aspect));
    return off;
}

// tformat of textureMode (Voodoo3 spec 8.67), kTexNone for formats the TMU lacks
inline uint32_t tex_format(PipeFmt f, bool vsa) {
    switch (f) {
    case PipeFmt::kB2G3R3Unorm: return kTexRgb332;
    case PipeFmt::kB5G6R5Unorm: return kTexRgb565;
    case PipeFmt::kB5G5R5A1Unorm: return kTexArgb1555;
    case PipeFmt::kB4G4R4A4Unorm: return kTexArgb4444;
    case PipeFmt::kB8G8R8A8Unorm: return vsa ? kTexArgb8888 : kTexNone;
    default: return kTexNone;
    }
}

// False for textures the hardware has no layout for
inline bool tex_layout(const pipe::Texture& t, bool vsa, TexLayout& o) {
    const bool flat = t.target == abi::PipeTexTarget::k2D || t.target == abi::PipeTexTarget::k1D;
    const uint32_t max = vsa ? 11u : 8u;
    if (!flat || t.depth > 1 || t.samples > 1 || tex_format(t.fmt, vsa) == kTexNone || !fixed::pow2(t.width) || !fixed::pow2(t.height)) return false;
    const uint32_t lw = fixed::log2_floor(t.width), lh = fixed::log2_floor(t.height);
    if (lw > max || lh > max) return false;
    o = {};
    o.s_wider = lw >= lh, o.large = o.s_wider ? lw : lh;
    o.aspect = (o.s_wider ? lw - lh : lh - lw), o.aspect = o.aspect > kMaxAspect ? kMaxAspect : o.aspect;
    o.cpp = pipe::fmt_info(t.fmt).bytes, o.big = o.large > 8;
    const uint32_t levels = t.levels ? t.levels : 1u, small = o.large >= levels - 1 ? o.large - (levels - 1) : 0u;
    const int64_t first = level_offset(o.large, o.aspect) * o.cpp;
    o.base = -(first & ~int64_t{15});
    const int64_t end = o.base + (level_offset(small, o.aspect) + static_cast<int64_t>(level_texels(small, o.aspect))) * o.cpp;
    o.size = static_cast<uint64_t>(end + 15) & ~uint64_t{15};
    return true;
}

// A level as stored: its byte offset in the texture, row width and rows; rep_* copies of each GL texel along an axis
struct LevelGeom {
    uint64_t off = 0;
    uint32_t width = 1, height = 1, rep_x = 1, rep_y = 1;
};
inline LevelGeom level_geom(const pipe::Texture& t, const TexLayout& o, uint32_t level) {
    LevelGeom g;
    const uint32_t l = o.large >= level ? o.large - level : 0u, small = l > o.aspect ? l - o.aspect : 0u;
    g.width = 1u << (o.s_wider ? l : small), g.height = 1u << (o.s_wider ? small : l);
    const uint32_t gw = t.width >> level ? t.width >> level : 1u, gh = t.height >> level ? t.height >> level : 1u;
    g.rep_x = g.width / gw, g.rep_y = g.height / gh;
    g.off = static_cast<uint64_t>(o.base + level_offset(l, o.aspect) * o.cpp);
    return g;
}

// A level as stored in the layout of the TMUs, cpp its texel size and size that of the whole texture
inline bool tex_geom(const pipe::Texture& t, bool vsa, uint32_t level, LevelGeom& g, uint32_t& cpp, uint64_t& size) {
    TexLayout l;
    if (!tex_layout(t, vsa, l)) return false;
    g = level_geom(t, l, level), cpp = l.cpp, size = l.size;
    return level < (t.levels ? t.levels : 1u);
}

// --- colour and depth buffers in tiles: x in bytes, strides in tiles ---

inline constexpr uint32_t kTiling = 1; // ColorSurf::tiling of a buffer in tiles

inline uint32_t tile_stride(uint32_t width, uint32_t cpp) { return (width * cpp + kTileX - 1u) / kTileX; }
inline uint64_t tile_bytes(uint32_t stride, uint32_t height) { return uint64_t{stride} * ((height + kTileY - 1u) / kTileY) * kTilePage; }
inline uint64_t tile_at(uint32_t stride, uint32_t x, uint32_t y) {
    return (uint64_t{y / kTileY} * stride + x / kTileX) * kTilePage + (y % kTileY) * kTileX + x % kTileX;
}

// Depth in tiles starts on an odd page and colour on an even one, as the X driver places them (allocateMemory): the two
// pages of a pixel are in different SGRAM banks. The depth buffer has kZsSlack bytes of room for that before its tiles.
inline constexpr uint64_t kZsSlack = 2 * kTilePage;
inline uint64_t zs_base(uint64_t off) {
    off = (off + kTilePage - 1u) & ~uint64_t{kTilePage - 1u};
    return off & kTilePage ? off : off + kTilePage;
}
inline bool zs_fmt(PipeFmt f, bool vsa) { return f == PipeFmt::kZ16Unorm || (vsa && f == PipeFmt::kZ24UnormS8Uint); }
inline uint64_t zs_bytes(PipeFmt f, bool vsa, uint32_t w, uint32_t h) {
    if (!zs_fmt(f, vsa) || !w || !h || w > 2048 || h > 2048) return 0;
    return kZsSlack + tile_bytes(tile_stride(w, pipe::fmt_info(f).bytes), h);
}
// Depth textures, which the TMUs cannot sample but the 3D engine draws to: one level in tiles
inline uint64_t zs_texture(const pipe::Texture& t, bool vsa) {
    const bool flat = t.target == abi::PipeTexTarget::k2D || t.target == abi::PipeTexTarget::kRect;
    return flat && t.depth <= 1 && t.samples <= 1 && t.levels <= 1 ? zs_bytes(t.fmt, vsa, t.width, t.height) : 0;
}

// --- the combine units: GL texture environments as the two texture units and the FBI do them ---

// What one unit does with a part of the colour: t its texture, p the previous result, c the primary colour, k its constant
enum class EnvCls : uint8_t { kKeep, kTex, kMul, kAdd, kDecal, kBlend, kPrim, kOther };

inline EnvCls env_class(const abi::PipeTexEnv& e, uint32_t unit, bool first, bool alpha) {
    const uint32_t op = alpha ? e.op_a : e.op_rgb;
    if ((alpha ? e.shift_a : e.shift_rgb) != 0) return EnvCls::kOther;
    const uint32_t* src = alpha ? e.src_a : e.src_rgb;
    const uint32_t* opd = alpha ? e.operand_a : e.operand_rgb;
    const uint32_t plain = static_cast<uint32_t>(alpha ? PipeEnvOperand::kAlpha : PipeEnvOperand::kColor);
    // t, p, c, k; previous is the primary colour on the first unit
    auto arg = [&](uint32_t i, uint32_t operand) -> int {
        if (opd[i] != operand) return -1;
        const uint32_t s = src[i];
        if (s == static_cast<uint32_t>(PipeEnvSrc::kTexture) || s == static_cast<uint32_t>(PipeEnvSrc::kTexture0) + unit) return 0;
        if (s == static_cast<uint32_t>(PipeEnvSrc::kPrevious)) return first ? 2 : 1;
        if (s == static_cast<uint32_t>(PipeEnvSrc::kPrimary)) return 2;
        if (s == static_cast<uint32_t>(PipeEnvSrc::kConstant)) return 3;
        return -1;
    };
    const int a0 = arg(0, plain), a1 = arg(1, plain);
    auto pair = [&](int x, int y) { return (a0 == x && a1 == y) || (a0 == y && a1 == x); };
    const int prev = first ? 2 : 1;
    switch (static_cast<PipeEnvOp>(op)) {
    case PipeEnvOp::kReplace: return a0 == 0 ? EnvCls::kTex : a0 == prev ? EnvCls::kKeep : a0 == 2 ? EnvCls::kPrim : EnvCls::kOther;
    case PipeEnvOp::kModulate: return pair(0, prev) ? EnvCls::kMul : EnvCls::kOther;
    case PipeEnvOp::kAdd: return pair(0, prev) ? EnvCls::kAdd : EnvCls::kOther;
    case PipeEnvOp::kInterpolate:
        if (alpha) return EnvCls::kOther;
        if (a0 == 0 && a1 == prev && arg(2, static_cast<uint32_t>(PipeEnvOperand::kAlpha)) == 0) return EnvCls::kDecal;
        if (a0 == 3 && a1 == prev && arg(2, plain) == 0) return EnvCls::kBlend;
        return EnvCls::kOther;
    default: return EnvCls::kOther;
    }
}

// Combine unit settings (9 bits) of the texture combine (Mesa tdfx CU_*)
inline constexpr uint32_t kCuZero = kCuZeroOther, kCuLocal = kCuZeroOther | kCuAddLocal, kCuOther = cu_msel(kMselZero);
inline constexpr uint32_t kCuMul = cu_msel(kMselLocal) | kCuReverse, kCuAdd = cu_msel(kMselZero) | kCuAddLocal;
constexpr uint32_t cu_mix(uint32_t m) { return kCuSubLocal | cu_msel(m) | kCuReverse | kCuAddLocal; } // (other - local) * m + local
// The FBI alpha unit adds its local alpha with add_alocal
constexpr uint32_t fbi_a(uint32_t cu) { return cu & kCuAddLocal ? (cu & ~kCuAddLocal) | kCuAddALocal : cu; }

struct Combine {
    uint32_t tc[2] = {kCuZero, kCuZero}, tca[2] = {kCuZero, kCuZero}; // TMU0, TMU1
    uint32_t cc = kCuLocal, cca = fbi_a(kCuLocal);
    uint32_t rgb_sel = kCpRgbTex, a_sel = kCpRgbTex;
    uint32_t color1 = 0;   // constant of the blend environment
    int unit[2] = {-1, -1}; // GL unit of TMU0, TMU1
    bool texture = false;
};

// What the FBI makes of the texture output (other) and the primary colour (local) for one unit
inline bool fbi_unit(EnvCls c, bool alpha, uint32_t& cu, uint32_t& sel) {
    sel = kCpRgbTex;
    switch (c) {
    case EnvCls::kKeep:
    case EnvCls::kPrim: cu = kCuLocal; break;
    case EnvCls::kTex: cu = kCuOther; break;
    case EnvCls::kMul: cu = kCuMul; break;
    case EnvCls::kAdd: cu = kCuAdd; break;
    case EnvCls::kDecal: cu = cu_mix(kMselTexA); break;
    case EnvCls::kBlend: cu = cu_mix(kMselTexRgb), sel = kCpRgbColor1; break;
    default: return false;
    }
    if (alpha) cu = fbi_a(cu);
    return true;
}

// Units 0 and 1 in the texture units (unit 0 on TMU1, unit 1 on TMU0) and the FBI. tmu0_a: what the alpha of TMU0
// has to be for the FBI (0 the texture of unit 0, 1 that of unit 1, -1 any)
inline bool two_units(EnvCls x, EnvCls y, bool alpha, uint32_t& tmu0, uint32_t& cu, uint32_t& sel, int& tmu0_a) {
    sel = kCpRgbTex, tmu0_a = -1;
    if (y == EnvCls::kTex) return tmu0 = kCuLocal, cu = kCuOther, true;
    if (y == EnvCls::kPrim) return tmu0 = kCuLocal, cu = kCuLocal, true;
    if (y == EnvCls::kKeep) {
        tmu0 = kCuOther;
        if (x == EnvCls::kDecal) tmu0_a = 0;
        return fbi_unit(x, alpha, cu, sel);
    }
    if (x == EnvCls::kTex) {
        cu = kCuOther;
        if (y == EnvCls::kMul) return tmu0 = kCuMul, true;
        if (y == EnvCls::kAdd) return tmu0 = kCuAdd, true;
        if (y == EnvCls::kDecal) return tmu0 = kCuSubLocal | cu_msel(kMselALocal) | kCuAddLocal, true; // (t0 - t1) * (1 - a1) + t1
        return false;
    }
    if (x == EnvCls::kKeep || x == EnvCls::kPrim) {
        tmu0 = kCuLocal;
        if (y == EnvCls::kDecal) tmu0_a = 1;
        return fbi_unit(y, alpha, cu, sel);
    }
    if ((x == EnvCls::kMul && y == EnvCls::kMul) || (x == EnvCls::kAdd && y == EnvCls::kAdd)) {
        tmu0 = x == EnvCls::kMul ? kCuMul : kCuAdd;
        return fbi_unit(x, alpha, cu, sel);
    }
    return false;
}

// units: the GL units with a texture the hardware samples; the result names what it approximates
inline Combine combine(const FbDev* dev, const pipe::Fixed& ff, uint32_t units, uint32_t tmus) {
    Combine c;
    if (!units) {
        c.cc = kCuLocal, c.cca = fbi_a(kCuLocal);
        return c;
    }
    c.texture = true;
    const uint32_t first = static_cast<uint32_t>(__builtin_ctz(units));
    const bool two = tmus > 1 && (units & ~(1u << first));
    if (!two) {
        if (units & ~(1u << first)) note(dev, "second texture unit");
        const abi::PipeTexEnv& e = ff.unit[first].env;
        c.unit[0] = static_cast<int>(first), c.tc[0] = kCuLocal, c.tca[0] = kCuLocal;
        uint32_t asel;
        if (!fbi_unit(env_class(e, first, true, false), false, c.cc, c.rgb_sel) || !fbi_unit(env_class(e, first, true, true), true, c.cca, asel)) {
            note(dev, "texture environment");
            c.cc = kCuMul, c.cca = fbi_a(kCuMul), c.rgb_sel = kCpRgbTex;
        }
        c.color1 = fixed::pack_constant(e.constant);
        return c;
    }
    const abi::PipeTexEnv &e0 = ff.unit[0].env, &e1 = ff.unit[1].env;
    c.unit[1] = 0, c.unit[0] = 1, c.tc[1] = kCuLocal, c.tca[1] = kCuLocal;
    int need = -1, has = -1;
    uint32_t asel;
    bool ok = two_units(env_class(e0, 0, true, false), env_class(e1, 1, false, false), false, c.tc[0], c.cc, c.rgb_sel, need);
    ok = ok && two_units(env_class(e0, 0, true, true), env_class(e1, 1, false, true), true, c.tca[0], c.cca, asel, has);
    if (ok && need >= 0) ok = (need == 0 && c.tca[0] == kCuOther) || (need == 1 && c.tca[0] == kCuLocal);
    if (!ok) {
        note(dev, "texture environment");
        c.tc[0] = c.tca[0] = kCuMul, c.cc = kCuMul, c.cca = fbi_a(kCuMul), c.rgb_sel = kCpRgbTex;
    }
    c.color1 = fixed::pack_constant(c.rgb_sel == kCpRgbColor1 && env_class(e1, 1, false, false) == EnvCls::kBlend ? e1.constant : e0.constant);
    return c;
}

inline uint32_t color_path(const Combine& c) {
    return c.rgb_sel | c.a_sel << kCpASelShift | c.cc << kCpCcShift | c.cca << kCpCcaShift | (c.texture ? kCpTexture : 0u);
}
inline uint32_t tex_combine(uint32_t tc, uint32_t tca) { return tc << kTmTcShift | tca << kTmTcaShift; }

// --- sampling: textureMode and tLOD of a binding ---

struct TmuRegs {
    uint32_t mode = 0, lod = 0, base = 0;
    float sscale = 256, tscale = 256;
    bool flat_s = false, flat_t = false; // one texel wide or high: a constant coordinate keeps it out of the LOD
};

// textureMode and tLOD of a binding stored in layout o, not its address; mirror: tLOD has the mirror bits (Banshee on)
inline void tmu_sampling(const FbDev* dev, const pipe::TexBinding& b, const TexLayout& o, bool vsa, bool mirror, uint32_t tc, uint32_t tca, TmuRegs& r) {
    const pipe::Texture& t = b.tex;
    const pipe::Sampler& s = b.samp;
    const uint32_t top = o.big ? 11u : 8u, last = t.levels ? t.levels - 1u : 0u;
    uint32_t lo = t.base_level < last ? t.base_level : last, hi = lo;
    if (s.mip != abi::PipeMipFilter::kNone) hi = t.max_level < last ? t.max_level : last, hi = hi < lo ? lo : hi;
    int32_t lodmin = static_cast<int32_t>(top - (o.large - lo)) * 4, lodmax = static_cast<int32_t>(top - (o.large - hi)) * 4;
    if (s.mip != abi::PipeMipFilter::kNone) {
        const int32_t a = lodmin, z = lodmax;
        auto q = [](float v) { return static_cast<int32_t>(gpu::fmath::clamp(v, 0.0f, 16.0f) * 4.0f + 0.5f); };
        lodmin = a + q(s.min_lod), lodmin = lodmin > z ? z : lodmin;
        lodmax = a + q(s.max_lod), lodmax = lodmax > z ? z : lodmax < lodmin ? lodmin : lodmax;
    }
    // the card picks the filter for magnification when its LOD meets lodmin, GL when the clamped LOD is 0 at most
    abi::PipeFilter min = s.min, mag = s.mag;
    if (s.max_lod <= 0.0f) min = mag;
    else if (s.min_lod > 0.0f) mag = min;
    float bias = s.lod_bias;
    if (s.mip != abi::PipeMipFilter::kNone && lodmax > lodmin) { // one level: nothing to pick or blend
        bias += 0.5f; // the card truncates the LOD to a level, GL rounds: this also moves the switch of the filters
        if (s.mip == abi::PipeMipFilter::kLinear) note(dev, "trilinear filtering");
        if (min != mag) note(dev, "mipmaps with other filters for minification and magnification");
    }
    const int32_t lbias = static_cast<int32_t>(gpu::fmath::clamp(bias, -8.0f, 7.75f) * 4.0f + (bias < 0 ? -0.5f : 0.5f));
    r.lod = static_cast<uint32_t>(lodmin) | static_cast<uint32_t>(lodmax) << kLodMaxShift | (static_cast<uint32_t>(lbias) & 0x3fu) << kLodBiasShift |
            o.aspect << kLodAspectShift | (o.s_wider ? kLodSWider : 0u) | (o.big ? kLodTBig : 0u);
    r.mode = kTmPersp | kTmClampW | tex_format(t.fmt, vsa) << kTmFmtShift | tex_combine(tc, tca);
    if (min == abi::PipeFilter::kLinear) r.mode |= kTmMinLinear;
    if (mag == abi::PipeFilter::kLinear) r.mode |= kTmMagLinear;
    for (uint32_t k = 0; k < 2; ++k) {
        switch (s.wrap[k]) {
        case abi::PipeWrap::kRepeat: break;
        case abi::PipeWrap::kMirroredRepeat: // tLOD bits 28, 29 from Banshee on
            if (mirror) r.lod |= k ? kLodMirrorT : kLodMirrorS;
            else note(dev, "mirrored repeat");
            break;
        case abi::PipeWrap::kClampToEdge: r.mode |= k ? kTmClampT : kTmClampS; break;
        case abi::PipeWrap::kClamp:
            r.mode |= k ? kTmClampT : kTmClampS;
            if (s.min == abi::PipeFilter::kLinear || s.mag == abi::PipeFilter::kLinear) note(dev, "clamp with the border");
            break;
        default: r.mode |= k ? kTmClampT : kTmClampS, note(dev, "texture border"); break;
        }
    }
    // texel units of the largest level the LOD counts from, the narrower side scaled by the aspect
    const float scale = static_cast<float>(1u << top), narrow = static_cast<float>(1u << (top - o.aspect));
    r.sscale = o.s_wider ? scale : narrow, r.tscale = o.s_wider ? narrow : scale;
    r.flat_s = t.width == 1, r.flat_t = t.height == 1;
}

inline bool tmu_regs(const FbDev* dev, const pipe::TexBinding& b, uint64_t vram, bool vsa, uint32_t tc, uint32_t tca, TmuRegs& r) {
    TexLayout o;
    if (!tex_layout(b.tex, vsa, o)) return false;
    const int64_t at = static_cast<int64_t>(vram) + o.base;
    if (at < 0 || at > static_cast<int64_t>(kTexBaseMask | (vsa ? 0x2000000u : 0u))) return false;
    r.base = static_cast<uint32_t>(at) & kTexBaseMask;
    if (vsa && (at & 0x2000000)) r.base |= 2u; // address bit 25
    tmu_sampling(dev, b, o, vsa, true, tc, tca, r);
    return true;
}

// --- Voodoo Graphics and Voodoo2: levels take the sizes of the table in the Voodoo2 specification (section 10), small
// ones more than their texels; texBaseAddr in 8 byte units points where the 256 level would start, it may wrap ---

// 4 byte units of the level of LOD lod (0: 256) at a texel size of cpp bytes
inline uint32_t sst_level_units(uint32_t lod, uint32_t aspect, uint32_t cpp) {
    static constexpr uint8_t kLog2[9][4] = {{14, 13, 12, 11}, {12, 11, 10, 9}, {10, 9, 8, 7}, {8, 7, 6, 5}, {6, 5, 4, 3},
                                            {4, 3, 2, 2},     {2, 1, 1, 1},     {0, 0, 0, 0}, {0, 0, 0, 0}};
    return (1u << kLog2[lod][aspect]) * (cpp == 1 ? 1u : 2u);
}
inline int64_t sst_level_offset(uint32_t lod, uint32_t aspect, uint32_t cpp) {
    int64_t off = 0;
    for (uint32_t i = 0; i < lod; ++i) off += sst_level_units(i, aspect, cpp);
    return off * 4;
}
// 8 and 16 bit textures up to 256 in the same formats as Banshee
inline bool sst_tex_layout(const pipe::Texture& t, TexLayout& o) {
    if (!tex_layout(t, false, o) || o.big) return false;
    const uint32_t levels = t.levels ? t.levels : 1u, first = 8u - o.large, last = first + levels - 1u;
    if (last > 8) return false;
    const int64_t start = sst_level_offset(first, o.aspect, o.cpp);
    o.base = -(start & ~int64_t{7});
    o.size = static_cast<uint64_t>(o.base + sst_level_offset(last + 1u, o.aspect, o.cpp) + 7) & ~uint64_t{7};
    return true;
}

// --- per-fragment operations ---

// Code of a blend factor of the colour (dst: the destination factor), false if the hardware has none
inline bool blend_rgb(PipeBlendFactor f, bool dst, bool vsa, bool dst_alpha, uint32_t& code) {
    switch (f) {
    case PipeBlendFactor::kZero: code = kBlendZero; return true;
    case PipeBlendFactor::kOne: code = kBlendOne; return true;
    case PipeBlendFactor::kSrcAlpha: code = kBlendSrcA; return true;
    case PipeBlendFactor::kOneMinusSrcAlpha: code = kBlendOmSrcA; return true;
    case PipeBlendFactor::kDstAlpha: code = dst_alpha ? kBlendDstA : kBlendOne; return true;
    case PipeBlendFactor::kOneMinusDstAlpha: code = dst_alpha ? kBlendOmDstA : kBlendZero; return true;
    case PipeBlendFactor::kDstColor: code = !dst ? kBlendColor : kBlendSame; return !dst || vsa;
    case PipeBlendFactor::kOneMinusDstColor: code = !dst ? kBlendOmColor : kBlendOmSame; return !dst || vsa;
    case PipeBlendFactor::kSrcColor: code = dst ? kBlendColor : kBlendSame; return dst || vsa;
    case PipeBlendFactor::kOneMinusSrcColor: code = dst ? kBlendOmColor : kBlendOmSame; return dst || vsa;
    case PipeBlendFactor::kSrcAlphaSaturate: code = dst_alpha ? kBlendSaturate : kBlendZero; return !dst;
    default: return false;
    }
}
// Of the alpha channel: colours stand for their alpha
inline bool blend_a(PipeBlendFactor f, bool dst, bool dst_alpha, uint32_t& code) {
    switch (f) {
    case PipeBlendFactor::kZero: code = kBlendZero; return true;
    case PipeBlendFactor::kOne: code = kBlendOne; return true;
    case PipeBlendFactor::kSrcColor:
    case PipeBlendFactor::kSrcAlpha: code = kBlendSrcA; return true;
    case PipeBlendFactor::kOneMinusSrcColor:
    case PipeBlendFactor::kOneMinusSrcAlpha: code = kBlendOmSrcA; return true;
    case PipeBlendFactor::kDstColor:
    case PipeBlendFactor::kDstAlpha: code = dst_alpha ? kBlendDstA : kBlendOne; return true;
    case PipeBlendFactor::kOneMinusDstColor:
    case PipeBlendFactor::kOneMinusDstAlpha: code = dst_alpha ? kBlendOmDstA : kBlendZero; return true;
    case PipeBlendFactor::kSrcAlphaSaturate: code = kBlendOne; return !dst;
    default: return false;
    }
}
inline bool blend_eq(PipeBlendEq e, bool vsa, uint32_t sub, uint32_t rev, uint32_t& bits) {
    bits = e == PipeBlendEq::kSubtract ? sub : e == PipeBlendEq::kReverseSubtract ? sub | rev : 0u;
    return e == PipeBlendEq::kAdd || (vsa && (e == PipeBlendEq::kSubtract || e == PipeBlendEq::kReverseSubtract));
}

// alphaMode and the blend equation bits of fogMode
inline uint32_t alpha_mode(const FbDev* dev, const pipe::State& st, bool vsa, bool dst_alpha, uint32_t& eq) {
    const pipe::Blend& b = st.blend[0];
    uint32_t m = 0;
    eq = 0;
    if (b.logic) note(dev, "logic operation");
    if (b.enable && !b.logic) {
        uint32_t s = kBlendOne, d = kBlendZero, sa = kBlendOne, da = kBlendZero, e1 = 0, e2 = 0;
        if (!blend_rgb(b.src_rgb, false, vsa, dst_alpha, s) || !blend_rgb(b.dst_rgb, true, vsa, dst_alpha, d)) {
            note(dev, "blend factor");
            s = kBlendSrcA, d = kBlendOmSrcA;
        }
        if (!blend_eq(b.eq_rgb, vsa, kFogRgbSub, kFogRgbReverse, e1)) note(dev, "blend equation");
        if (dst_alpha) {
            if (!blend_a(b.src_a, false, dst_alpha, sa) || !blend_a(b.dst_a, true, dst_alpha, da)) {
                note(dev, "blend factor");
                sa = kBlendOne, da = kBlendZero;
            }
            if (!blend_eq(b.eq_a, vsa, kFogASub, kFogAReverse, e2)) note(dev, "blend equation");
        }
        m |= kAlphaBlend | s << 8 | d << 12 | sa << 16 | da << 20;
        eq = e1 | e2;
    }
    const abi::PipeCompare f = st.ff->alpha_func;
    if (f != abi::PipeCompare::kAlways) m |= kAlphaFunc | static_cast<uint32_t>(f) << 1 | fixed::unorm8(st.ff->alpha_ref) << 24;
    return m;
}

inline uint32_t stencil_op(abi::PipeStencilOp o) { return static_cast<uint32_t>(o) & 7u; } // KEEP0 ... DECR_WRAP7 in GL order

// The 8x4 stipple pattern of a 32x32 polygon stipple that repeats in it, h: rows of the target (lower left origin)
inline bool stipple_pattern(const pipe::State& st, uint32_t h, uint32_t& pat) {
    const bool flip = st.rs.flags & abi::kPipeRsFragCoordLowerLeft;
    bool exact = true;
    pat = 0;
    auto row = [&](uint32_t y) { return st.rs.poly_stipple[(flip ? h - 1u - y : y) & 31u]; };
    for (uint32_t y = 0; y < 32; ++y) {
        const uint32_t r = row(y), want = row(y & 3u);
        exact &= r == want && ((r >> 8) | r << 24) == r;
    }
    for (uint32_t y = 0; y < 4; ++y)
        for (uint32_t x = 0; x < 8; ++x) // bit (y & 3) * 8 + (7 - (x & 7)) covers pixel x, y
            if (row(y) >> (31 - x) & 1u) pat |= 1u << (y * 8 + 7 - x);
    return exact;
}

// The fog table of the vertex fog factor in Wfbi: alpha 1 - f at w = 1 / f (Glide guFogTableIndexToW)
inline void fog_table(uint32_t (&regs)[kFogTableRegs]) {
    uint32_t a[65];
    for (uint32_t i = 0; i < 64; ++i) {
        const float w = static_cast<float>(1u << (3 + (i >> 2))) / static_cast<float>(8 - (i & 3));
        a[i] = fixed::unorm8(1.0f - 1.0f / w);
    }
    a[64] = a[63];
    for (uint32_t n = 0; n < kFogTableRegs; ++n) {
        const uint32_t e0 = a[2 * n], e1 = a[2 * n + 1];
        const uint32_t d0 = (a[2 * n + 1] - e0 < 31u ? a[2 * n + 1] - e0 : 31u) << 2, d1 = (a[2 * n + 2] - e1 < 31u ? a[2 * n + 2] - e1 : 31u) << 2;
        regs[n] = e1 << 24 | d1 << 16 | e0 << 8 | d0;
    }
}

// What a draw renders to: size of the clip area, pixel sizes, fbzMode bits of the target (the draw buffer of SST-1 and CVG)
struct DrawTargets {
    bool color = false, z = false;
    uint32_t w = 0, h = 0, cpp = 2, zcpp = 2, fbz = 0;
};

// A 16-bit value as the 565 colour whose truncation from 8 bits keeps every bit
inline uint32_t expand565(uint32_t v) { return ((v >> 11) & 31u) << 19 | ((v >> 5) & 63u) << 10 | (v & 31u) << 3; }

// Registers of one draw
struct Draw3d {
    uint32_t color_path = 0, fog_mode = 0, alpha_mode = 0, fbz_mode = 0, render_mode = 0, stencil_mode = 0, stencil_op = 0;
    uint32_t clip_lr = 0, clip_bt = 0, color0 = 0, color1 = 0, fog_color = 0, stipple = 0;
    uint32_t col_addr = 0, col_stride = 0, aux_addr = 0, aux_stride = 0;
    TmuRegs tmu[2];
    int unit[2] = {-1, -1};  // GL unit of the coordinates of TMU0, TMU1
    uint32_t setup = 0;      // packet 3 parameters
    uint32_t vdw = 0;        // dwords of a vertex
    bool fog = false;        // Wfbi holds the fog factor
    bool sum = false;        // the secondary colour goes into the primary one
    float zscale = 65535.0f;
    uint64_t target_off = 0, target_bytes = 0, aux_off = 0, aux_bytes = 0;
};

} // namespace fb::voodoo
