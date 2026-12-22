// Fixed-function state of the pipe commands as SiS 315 register values
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/shader/fmath.h"
#include "drivers/common/fixed_util.h"
#include "drivers/common/tnl.h"
#include "drivers/fb_drv.h"
#include "drivers/sis-315/hw.h"

namespace fb::sis315 {

namespace pipe = gpu::pipe;
namespace fm = gpu::fmath;
using abi::PipeEnvOp;
using abi::PipeEnvOperand;
using abi::PipeEnvSrc;
using abi::PipeFmt;
using abi::PipeTexTarget;
using namespace fb::fixed;

constexpr uint32_t kStageRegs = 24, kMaxTarget = 2048;

// Registers of the 3D state, in the order they are sent
enum RegId : uint32_t {
    kR8b90, kR8b94, kR8b98, kREn0, kREn1, kR8ae4, kRZSet, kRZMask, kRZAddr, kRAlpha, kRDstSet, kRDstMask, kRDstAddr,
    kRFog, kRFogP1, kRFogP0, kRFogDensity, kRBlend, kRBlendColor, kRStencil, kRStencilOp, kRClipY, kRClipX, kR8a84,
    kR8a88, kREnvColor, kRComb0, kRComb1, kRCombA0, kRCombA1, kRStage0,
    kRPrim = kRStage0 + kTexStages * kStageRegs, kR8adc, kRVtxStride, kRVtxMask, kRVtxSlot0, kRVtxSlot1, kRegCount,
};

constexpr uint32_t reg_addr(uint32_t i) {
    constexpr uint16_t kAddr[kRStage0] = {0x8b90, 0x8b94, 0x8b98, 0x8b00, 0x8b04, 0x8ae4, 0x8b08, 0x8b0c, 0x8b14, 0x8b18,
                                          0x8b20, 0x8b24, 0x8b28, 0x8b3c, 0x8b44, 0x8b40, 0x8b48, 0x8b5c, 0x8b60, 0x8b50,
                                          0x8b54, 0x8b64, 0x8b68, 0x8a84, 0x8a88, 0x8d30, 0x8d34, 0x8d38, 0x8d44, 0x8d48};
    constexpr uint16_t kVtx[kRegCount - kRPrim] = {0x8ae8, 0x8adc, 0x8ae0, 0x8aac, 0x8ab0, 0x8ab4};
    if (i < kRStage0) return kAddr[i];
    if (i < kRPrim) return tex_stage((i - kRStage0) / kStageRegs) + (i - kRStage0) % kStageRegs * 4u;
    return kVtx[i - kRPrim];
}

// A register image; only the registers set are sent
struct Regs {
    uint32_t v[kRegCount] = {};
    bool on[kRegCount] = {};
    void set(uint32_t i, uint32_t val) { v[i] = val, on[i] = true; }
    uint32_t operator[](uint32_t i) const { return v[i]; }
    void stage(uint32_t s, uint32_t off, uint32_t val) { set(kRStage0 + s * kStageRegs + off / 4u, val); }
    void orr(uint32_t i, uint32_t bits) { set(i, v[i] | bits); }
};

// The registers every draw starts from (frame state of the ICD)
inline void base_regs(Regs& r) {
    r.set(kR8b90, 0x00f0f0f0), r.set(kR8b94, 0x0000f0f0), r.set(kR8b98, 0xf1111f1f);
    r.set(kREn0, kEn0Base), r.set(kREn1, kEn1Base), r.set(kR8ae4, 0), r.set(kRZMask, 0xffffffffu);
    r.set(kRAlpha, 0x07000000), r.set(kRDstMask, 0xffffffffu), r.set(kRBlend, kBlendOff);
    r.set(kR8a84, k8a84Base), r.set(kR8a88, 0x3f800000);
}

// --- Targets ---

inline uint32_t color_format(PipeFmt f) {
    return f == PipeFmt::kB5G6R5Unorm ? kDstRgb565 : f == PipeFmt::kB8G8R8A8Unorm ? kDstArgb8888 : 0u;
}
inline bool depth_format(PipeFmt f) { return f == PipeFmt::kZ16Unorm || f == PipeFmt::kZ24UnormS8Uint; }

// --- Texture layout: levels one after the other, rows and starts 16 byte aligned ---

inline uint32_t tex_format(PipeFmt f) {
    switch (f) {
    case PipeFmt::kB8G8R8A8Unorm: return kTexA8R8G8B8;
    case PipeFmt::kB5G6R5Unorm: return kTexR5G6B5;
    case PipeFmt::kB4G4R4A4Unorm: return kTexA4R4G4B4;
    case PipeFmt::kB5G5R5A1Unorm: return kTexA1R5G5B5;
    case PipeFmt::kBc1Unorm: return kTexDxt1;
    case PipeFmt::kBc2Unorm: return kTexDxt3;
    case PipeFmt::kBc3Unorm: return kTexDxt5;
    default: return 0;
    }
}
inline bool tex_alpha(PipeFmt f) { return f != PipeFmt::kB5G6R5Unorm; }

struct Layout {
    PipeFmt fmt;
    uint32_t width, height;
    Layout(PipeFmt f, uint32_t w, uint32_t h) : fmt(f), width(w), height(h) {}
    explicit Layout(const pipe::Texture& t) : Layout(t.fmt, t.width, t.height) {}
    static uint32_t dim(uint32_t d, uint32_t l) { return d >> l ? d >> l : 1u; }
    uint32_t block() const { return pipe::fmt_info(fmt).compressed ? 4u : 1u; }
    uint32_t pitch(uint32_t l) const {
        return align_to((dim(width, l) + block() - 1u) / block() * pipe::fmt_info(fmt).bytes, 16u);
    }
    uint32_t rows(uint32_t l) const { return (dim(height, l) + block() - 1u) / block(); }
    uint32_t offset(uint32_t l) const {
        uint32_t o = 0;
        for (uint32_t i = 0; i < l; ++i) o += pitch(i) * rows(i);
        return o;
    }
};

inline bool texture_ok(const pipe::Texture& t) {
    const bool flat = t.target == PipeTexTarget::k2D || t.target == PipeTexTarget::k1D;
    return flat && tex_format(t.fmt) && t.driver_layout && !t.stencil && pow2(t.width) && pow2(t.height) &&
           t.width <= kMaxTex && t.height <= kMaxTex && t.levels <= kTexLevels;
}

inline uint32_t wrap_bits(const FbDev* dev, const pipe::Sampler& s, bool one_d) {
    uint32_t r = 0;
    for (uint32_t i = 0; i < 2; ++i) {
        abi::PipeWrap w = one_d && i ? abi::PipeWrap::kRepeat : s.wrap[i];
        if (w == abi::PipeWrap::kMirrorClampToEdge) note(dev, "mirror clamp to edge"), w = abi::PipeWrap::kClampToEdge;
        if (w == abi::PipeWrap::kClamp && (s.mag == abi::PipeFilter::kLinear || tnl::min_filter(s) == abi::PipeFilter::kLinear))
            note(dev, "GL_CLAMP with linear filtering");
        const uint32_t m = w == abi::PipeWrap::kRepeat ? kWrapRepeat : w == abi::PipeWrap::kMirroredRepeat ? kWrapMirror
                         : w == abi::PipeWrap::kClampToBorder ? kWrapBorder : kWrapClamp; // GL_CLAMP as clamp to edge
        r |= m << i;
    }
    return r;
}

inline uint32_t lod_bias(const FbDev* dev, float bias) { // s4.5
    if (bias < -16.0f || bias > 15.96875f) note(dev, "texture LOD bias outside of -16 to 16");
    return static_cast<uint32_t>(fm::iround(fm::clamp(bias, -16.0f, 15.96875f) * 32.0f)) & 0x3ffu;
}

// Levels of a binding the hardware samples: the LOD clamps only select the levels
inline void level_range(const pipe::TexBinding& b, uint32_t& first, uint32_t& last) {
    const pipe::Texture& t = b.tex;
    const pipe::Sampler& s = b.samp;
    const uint32_t top = t.levels - 1u, end = t.max_level < top ? t.max_level : top;
    first = last = t.base_level < end ? t.base_level : end;
    if (s.mip == abi::PipeMipFilter::kNone || first == end) return;
    if (s.min_lod > 0.0f) first += static_cast<uint32_t>(fm::ifloor(fm::min(s.min_lod, 16.0f)));
    first = first < end ? first : end;
    last = t.base_level + static_cast<uint32_t>(fm::ifloor(fm::clamp(s.max_lod, 0.0f, 16.0f) + 0.5f));
    last = last < end ? last : end;
    last = last > first ? last : first;
}

// Stage block of a texture; sel: [3:0] of the control word
inline void texture_regs(const FbDev* dev, const pipe::TexBinding& b, uint32_t stage, uint32_t sel, Regs& r) {
    const pipe::Texture& t = b.tex;
    const pipe::Sampler& s = b.samp;
    const Layout layout(t);
    uint32_t first, last;
    level_range(b, first, last);
    const uint32_t wrap = wrap_bits(dev, s, t.target == PipeTexTarget::k1D);
    r.stage(stage, kTexCtl, tex_format(t.fmt) << 24 | wrap << 16 | (last - first) << 8 | sel);
    uint32_t filt = s.mag == abi::PipeFilter::kLinear ? kFiltMagLinear : 0u;
    if (tnl::min_filter(s) == abi::PipeFilter::kLinear) filt |= kFiltMinLinear;
    if (last > first) filt |= (s.mip == abi::PipeMipFilter::kLinear ? kFiltMipLinear : kFiltMipNearest) | lod_bias(dev, s.lod_bias) << 5;
    r.stage(stage, kTexFilter, filt);
    r.stage(stage, kTexSize, Layout::dim(t.width, first) << 12 | Layout::dim(t.height, first));
    r.stage(stage, kTex0c, 0x80808080u), r.stage(stage, kTex10, 0);
    r.stage(stage, kTexBorder, pack_constant(s.border));
    uint32_t word = 0;
    for (uint32_t l = first; l <= last; ++l) {
        const uint32_t i = l - first, code = tex_pitch_code(layout.pitch(l));
        r.stage(stage, tex_level(i), static_cast<uint32_t>(t.mem.vram) + layout.offset(l));
        word = i & 1u ? word | code : code << 16;
        if ((i & 1u) || l == last) r.stage(stage, tex_pitch(i), word);
    }
}

// --- Combiners: (A + B) * C + D per stage, units packed into consecutive stages ---

struct Stages {
    uint32_t n = 0;                        // stages of user textures
    uint32_t unit[kTexStages] = {};        // unit of each stage
    int32_t of_unit[abi::kPipeFixedUnits]; // stage of each unit, -1: none
    PipeFmt fmt[kTexStages] = {};
};

struct Env {
    const abi::PipeTexEnv& e;
    const Stages& st;
    uint32_t stage;

    static bool is_tex(uint32_t src) {
        return src == static_cast<uint32_t>(PipeEnvSrc::kTexture) || src >= static_cast<uint32_t>(PipeEnvSrc::kTexture0);
    }
    // Stage of the texture an argument reads, false for a unit without one
    bool tex_stage(uint32_t src, uint32_t& s) const {
        if (src == static_cast<uint32_t>(PipeEnvSrc::kTexture)) return s = stage, true;
        const uint32_t u = src - static_cast<uint32_t>(PipeEnvSrc::kTexture0);
        if (u >= abi::kPipeFixedUnits || st.of_unit[u] < 0) return false;
        return s = static_cast<uint32_t>(st.of_unit[u]), true;
    }
    uint32_t code(uint32_t src, uint32_t s) const {
        if (is_tex(src)) return kCsTexture0 + s;
        const auto v = static_cast<PipeEnvSrc>(src);
        return v == PipeEnvSrc::kConstant ? kCsConst : v == PipeEnvSrc::kPrimary ? kCsPrimary : kCsPrevious;
    }
    bool usable() const {
        uint32_t s;
        for (uint32_t i = 0; i < 3; ++i)
            if ((is_tex(e.src_rgb[i]) && !tex_stage(e.src_rgb[i], s)) || (is_tex(e.src_a[i]) && !tex_stage(e.src_a[i], s)))
                return false;
        return true;
    }
    // The alpha of a texture without alpha is one
    uint32_t color(uint32_t i) const {
        uint32_t s = stage;
        const uint32_t src = e.src_rgb[i], op = e.operand_rgb[i] & 3u;
        if (is_tex(src)) tex_stage(src, s);
        if (is_tex(src) && op >= static_cast<uint32_t>(PipeEnvOperand::kAlpha) && !tex_alpha(st.fmt[s])) return op & 1u ? kCZero : kCOne;
        return carg(code(src, s), op);
    }
    uint32_t alpha(uint32_t i) const {
        uint32_t s = stage;
        const uint32_t src = e.src_a[i];
        const bool inv = e.operand_a[i] & 1u;
        if (is_tex(src)) tex_stage(src, s);
        if (is_tex(src) && !tex_alpha(st.fmt[s])) return inv ? kAZero : kAOne;
        return aarg(code(src, s), inv);
    }
    // A, B, C, D and subtract of an operation (Mesa sis315_combine.c)
    static void args(PipeEnvOp op, const uint32_t* a, uint32_t zero, uint32_t one, uint32_t half, uint32_t* o, bool& sub) {
        sub = false;
        switch (op) {
        case PipeEnvOp::kModulate: o[0] = a[0], o[1] = zero, o[2] = a[1], o[3] = zero; break;
        case PipeEnvOp::kAdd: o[0] = a[0], o[1] = a[1], o[2] = one, o[3] = zero; break;
        case PipeEnvOp::kAddSigned: o[0] = a[0], o[1] = half, o[2] = one, o[3] = a[1], sub = true; break;
        case PipeEnvOp::kInterpolate: o[0] = a[0], o[1] = a[1], o[2] = a[2], o[3] = a[1], sub = true; break;
        case PipeEnvOp::kSubtract: o[0] = a[0], o[1] = a[1], o[2] = one, o[3] = zero, sub = true; break;
        default: o[0] = a[0], o[1] = zero, o[2] = one, o[3] = zero; break;
        }
    }
    void words(uint32_t& cw, uint32_t& aw) const {
        uint32_t ca[3], aa[3], co[4], ao[4];
        bool csub, asub;
        for (uint32_t i = 0; i < 3; ++i) ca[i] = color(i), aa[i] = alpha(i);
        const auto op = static_cast<PipeEnvOp>(e.op_rgb);
        const bool dot = op == PipeEnvOp::kDot3Rgb || op == PipeEnvOp::kDot3Rgba;
        args(dot ? PipeEnvOp::kAdd : op, ca, kCZero, kCOne, carg(kCsHalf, 0), co, csub);
        args(static_cast<PipeEnvOp>(e.op_a), aa, kAZero, kAOne, aarg(kCsHalf, false), ao, asub);
        cw = comb_cword(co[0], co[1], co[2], co[3], csub, e.shift_rgb & 3u, dot);
        aw = op == PipeEnvOp::kDot3Rgba ? kDot3RgbaAlpha : comb_aword(ao[0], ao[1], ao[2], ao[3], asub, e.shift_a & 3u);
    }
};

constexpr uint32_t kPassColor = comb_cword(kCZero, kCZero, kCZero, carg(kCsPrevious, 0), false, 0, false);
constexpr uint32_t kPassAlpha = comb_aword(kAZero, kAZero, kAZero, aarg(kCsPrevious, false), false, 0);

// Combiner words of the user stages; one environment colour serves both
inline void combiner_regs(const FbDev* dev, const pipe::State& st, const Stages& stages, Regs& r) {
    bool have_const = false;
    uint32_t constant = 0;
    for (uint32_t s = 0; s < stages.n; ++s) {
        const abi::PipeTexEnv& e = st.ff->unit[stages.unit[s]].env;
        const Env env{e, stages, s};
        uint32_t cw = kPassColor, aw = kPassAlpha;
        if (static_cast<PipeEnvOp>(e.op_rgb) > PipeEnvOp::kDot3Rgba || static_cast<PipeEnvOp>(e.op_a) > PipeEnvOp::kSubtract)
            note(dev, "texture environment operation");
        if (env.usable()) env.words(cw, aw); // a crossbar source without a texture disables the stage (ARB spec)
        bool uses = false;
        for (uint32_t i = 0; i < 3; ++i)
            uses |= e.src_rgb[i] == static_cast<uint32_t>(PipeEnvSrc::kConstant) || e.src_a[i] == static_cast<uint32_t>(PipeEnvSrc::kConstant);
        const uint32_t c = pack_constant(e.constant);
        if (uses && have_const && c != constant) note(dev, "texture environment colour of each unit");
        if (uses && !have_const) have_const = true, constant = c;
        r.set(kRComb0 + s, cw), r.set(kRCombA0 + s, aw);
    }
    r.set(kREnvColor, constant);
}

// --- Fragments ---

inline uint32_t blend_factor(const FbDev* dev, abi::PipeBlendFactor f, bool dst, bool& constant) {
    using F = abi::PipeBlendFactor;
    switch (f) {
    case F::kZero: return 0;
    case F::kOne: return 1;
    case F::kSrcColor: return 2;
    case F::kOneMinusSrcColor: return 3;
    case F::kSrcAlpha: return 4;
    case F::kOneMinusSrcAlpha: return 5;
    case F::kDstAlpha: return 6;
    case F::kOneMinusDstAlpha: return 7;
    case F::kDstColor: return 8;
    case F::kOneMinusDstColor: return 9;
    case F::kSrcAlphaSaturate:
        if (!dst) return 0xa;
        break;
    case F::kConstColor: constant = true; return dst ? 0xb : 0xd;
    case F::kOneMinusConstColor: constant = true; return dst ? 0xc : 0xe;
    case F::kConstAlpha: constant = true; return dst ? 0xd : 0xf;
    case F::kOneMinusConstAlpha: constant = true; return dst ? 0xe : 0x10;
    default: break;
    }
    note(dev, "blend factor");
    return 1;
}

// 0x8b5c; constant factors take the vendor codes with 0x8b60 packed like the ICD, whose effect is unproven
inline void blend_regs(const FbDev* dev, const pipe::State& st, Regs& r) {
    const pipe::Blend& b = st.blend[0];
    bool constant = false;
    const uint32_t src = blend_factor(dev, b.src_rgb, false, constant), dst = blend_factor(dev, b.dst_rgb, true, constant);
    uint32_t eq = 0;
    switch (b.eq_rgb) {
    case abi::PipeBlendEq::kSubtract: eq = 1; break;
    case abi::PipeBlendEq::kMax: eq = 2; break;
    case abi::PipeBlendEq::kMin: eq = 3; break;
    case abi::PipeBlendEq::kAdd: break;
    default: note(dev, "blend equation"); break; // the vendor draws reverse subtract as add on the 315
    }
    if (b.src_a != b.src_rgb || b.dst_a != b.dst_rgb || b.eq_a != b.eq_rgb) note(dev, "separate alpha blending");
    if (constant) note(dev, "blend constant");
    r.set(kRBlend, eq << 24 | kBlendOn | src << 4 | dst);
    const float* c = st.blend_color;
    r.set(kRBlendColor, constant ? unorm8(c[0]) << 24 | unorm8(c[1]) << 16 | unorm8(c[2]) << 8 | unorm8(c[3]) : 0u);
    r.orr(kREn0, kEn0Blend);
}

inline uint32_t color_mask(PipeFmt f, uint32_t m) {
    if ((m & 15u) == 15u) return 0xffffffffu;
    return f == PipeFmt::kB5G6R5Unorm ? plane_mask(f, m) & 0xffffu : plane_mask(f, m);
}

// Blending, colour mask, tests, fog and colour sum
inline void fragment_regs(const FbDev* dev, const pipe::State& st, bool color, Regs& r) {
    const pipe::Blend& b = st.blend[0];
    const bool has_z = st.zs.valid(), z24 = has_z && st.zs.fmt == PipeFmt::kZ24UnormS8Uint;
    uint32_t rop = kRopCopy;
    if (color && b.logic) rop = logic_rop(b.logic_op);
    else if (color && b.enable) blend_regs(dev, st, r);
    const uint32_t cmask = color ? color_mask(st.color[0].fmt, b.color_mask) : 0u;
    r.set(kRDstMask, cmask), r.orr(kRDstSet, rop << 24);
    if (cmask != 0xffffffffu) r.orr(kREn1, kEn1CMask);

    const bool depth = has_z && st.ds.depth_test, zwrite = depth && st.ds.depth_write, stencil = z24 && st.ds.stencil;
    r.orr(kRZSet, (depth ? sis::compare_code(static_cast<uint32_t>(st.ds.depth_func)) : kZFuncTestOff) << 16);
    if (depth) r.orr(kREn0, kEn0ZTest);
    if (zwrite || stencil) r.orr(kREn0, kEn0ZWrite);
    if (stencil) {
        const pipe::Stencil &s = st.ds.front, &k = st.ds.back;
        if (s.func != k.func || s.fail != k.fail || s.zfail != k.zfail || s.zpass != k.zpass || s.ref != k.ref ||
            s.mask != k.mask || s.writemask != k.writemask)
            note(dev, "two-sided stencil");
        auto op = [](abi::PipeStencilOp o) { return static_cast<uint32_t>(o) & 7u; }; // the pipe order is the hardware's
        r.set(kRZMask, (zwrite ? 0x00ffffffu : 0u) | uint32_t{s.writemask} << 24);
        r.set(kRStencil, uint32_t{sis::compare_code(static_cast<uint32_t>(s.func))} << 24 | uint32_t{s.ref} << 8 | s.mask);
        r.set(kRStencilOp, uint32_t{s.writemask} << 24 | op(s.fail) << 20 | op(s.zfail) << 16 | op(s.zpass) << 12);
        r.orr(kREn0, kEn0Stencil), r.orr(kREn1, kEn1ZMask);
    } else if (z24 && zwrite) {
        r.set(kRZMask, 0x00ffffffu), r.orr(kREn1, kEn1ZMask); // depth writes keep the stencil
    }

    const pipe::Fixed& ff = *st.ff;
    if (ff.alpha_func != abi::PipeCompare::kAlways) r.orr(kREn0, kEn0AlphaTest);
    r.set(kRAlpha, uint32_t{sis::compare_code(static_cast<uint32_t>(ff.alpha_func))} << 24 | unorm8(ff.alpha_ref) << 16);
    if (ff.fog != abi::PipeFog::kOff) {
        const float fc[4] = {ff.fog_color[0], ff.fog_color[1], ff.fog_color[2], 0.0f};
        r.orr(kREn0, kEn0Fog);
        r.set(kRFog, kFogVertex | (pack_constant(fc) & 0xffffffu));
        r.set(kRFogP1, 0), r.set(kRFogP0, 0), r.set(kRFogDensity, 0);
    }
    if (pipe::color_sum(ff)) r.orr(kREn1, kEn1Specular);
}

// Rows of the polygon stipple by target row modulo 32
inline void stipple_rows(const pipe::State& st, uint32_t h, uint32_t* rows) {
    const pipe::CoordRows cr = pipe::coord_rows(st.rs.flags, st.rs.coord_row, h);
    for (uint32_t y = 0; y < 32; ++y)
        rows[y] = st.rs.poly_stipple[static_cast<uint32_t>(fm::ifloor(cr.scale * (static_cast<float>(y) + 0.5f) + cr.offset)) & 31u];
}

} // namespace fb::sis315
