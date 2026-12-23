// sis-300: texture layout, formats, texture environments and the register values of a draw (300 and 6326)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/sis-300/state.h"

namespace fb::sis300 {

using abi::PipeBlendFactor;
using abi::PipeCompare;
using abi::PipeEnvOp;
using abi::PipeEnvOperand;
using abi::PipeEnvSrc;
using abi::PipeTexTarget;
using abi::PipeWrap;

const uint32_t kCombine300[2][kMKinds] = {
    {0xa1485000, 0xc1485000, 0xa1705000, 0xc534c001, 0x4530c001, 0x63230000, 0xc3230000, 0x63c30000, 0x46c60001},
    {0xa1485000, 0xe1485000, 0xa1785000, 0xe5394001, 0x45394001, 0xa3230000, 0xe3230000, 0xa3e30000, 0x4aea0001},
};

namespace {

// 300 TextureSet / TextureMip
constexpr uint32_t kTsWrapU = 0x10000, kTsWrapV = 0x20000, kTsMirrorU = 0x40000, kTsMirrorV = 0x80000,
                   kTsClampU = 0x100000, kTsClampV = 0x200000, kTsBorderU = 0x400000, kTsBorderV = 0x800000;
constexpr uint32_t kTmMagLinear = 0x20000, kTmLinear = 0x4000, kTmNmn = 0x8000, kTmNml = 0x10000, kTmLmn = 0xc000,
                   kTmLml = 0x14000, kTmBias = 0x3ff0;
// 6326 TextureSet
constexpr uint32_t k6TsWrapU = 0x10000, k6TsWrapV = 0x20000, k6TsMirrorU = 0x40000, k6TsMirrorV = 0x80000,
                   k6TsClampU = 0x100000, k6TsClampV = 0x200000, k6TsBorder = 0x800000, k6TsMagLinear = 0x8;
constexpr uint32_t k6TbCFrag = 0x04000000, k6TbCModulate = 0x08000000, k6TbCDecal = 0x10000000, k6TbAFrag = 0x01000000,
                   k6TbAModulate = 0x02000000;

bool is_tex(uint32_t s, uint32_t unit) {
    return s == static_cast<uint32_t>(PipeEnvSrc::kTexture) || s == static_cast<uint32_t>(PipeEnvSrc::kTexture0) + unit;
}
// The stage's input: the previous stage, or the vertex colour in the first stage
bool is_prev(uint32_t s, bool first) {
    return s == static_cast<uint32_t>(PipeEnvSrc::kPrevious) || (first && s == static_cast<uint32_t>(PipeEnvSrc::kPrimary));
}
bool is_const(uint32_t s) { return s == static_cast<uint32_t>(PipeEnvSrc::kConstant); }
constexpr uint32_t kColor = static_cast<uint32_t>(PipeEnvOperand::kColor), kAlpha = static_cast<uint32_t>(PipeEnvOperand::kAlpha);

// The classic environments as combine arguments: texel, fragment, product, decal and GL_BLEND
enum class Env { kNone, kTex, kFrag, kModulate, kDecal, kBlend, kOne };
Env classify(PipeEnvOp op, const uint32_t* src, const uint32_t* opnd, uint32_t want, uint32_t unit, bool first) {
    switch (op) {
    case PipeEnvOp::kReplace:
        if (opnd[0] != want) return Env::kNone;
        return is_tex(src[0], unit) ? Env::kTex : is_prev(src[0], first) ? Env::kFrag : Env::kNone;
    case PipeEnvOp::kModulate:
        if (opnd[0] != want || opnd[1] != want) return Env::kNone;
        return (is_tex(src[0], unit) && is_prev(src[1], first)) || (is_prev(src[0], first) && is_tex(src[1], unit)) ? Env::kModulate : Env::kNone;
    case PipeEnvOp::kInterpolate:
        if (opnd[0] != want || opnd[1] != want || !is_prev(src[1], first)) return Env::kNone;
        if (want == kColor && is_tex(src[0], unit) && is_tex(src[2], unit) && opnd[2] == kAlpha) return Env::kDecal;
        if (is_const(src[0]) && is_tex(src[2], unit) && opnd[2] == want) return Env::kBlend;
        return Env::kNone;
    default: return Env::kNone;
    }
}

} // namespace

uint32_t tex_max_log2(Gen g) { return g == Gen::k6326 ? k6TexMaxLog2 : kTexMaxLog2; }

uint32_t tex_pitch_300(uint32_t pitch) {
    if (!pitch) return 0;
    const uint32_t shift = static_cast<uint32_t>(__builtin_ctz(pitch));
    return (pitch >> shift) > 511 || shift > 15 ? 0 : (pitch >> shift) | shift << 9;
}

bool Layout::init(Gen g, PipeFmt fmt, uint32_t w, uint32_t h, uint32_t n) {
    cpp = pipe::fmt_info(fmt).bytes, levels = n;
    const uint32_t max = g == Gen::k6326 ? k6TexLevels : kTexMaxLog2 + 1;
    if (!w || !h || !n || n > max || !pow2(w) || !pow2(h) || (cpp != 1 && cpp != 2 && cpp != 4)) return false;
    off[0] = 0;
    for (uint32_t l = 0; l < n; ++l) {
        const uint32_t lw = fm::max(w >> l, 1u), lh = fm::max(h >> l, 1u);
        pitch[l] = g == Gen::k6326 ? fm::max(lw * cpp, 4u) : lw * cpp; // power-of-two widths: already a power of two
        off[l + 1] = off[l] + align_to(pitch[l] * lh, 32);
    }
    return true;
}

uint32_t texel_format(Gen g, PipeFmt fmt) {
    const bool old = g == Gen::k6326;
    switch (fmt) {
    case PipeFmt::kB8G8R8A8Unorm: return 0x73;
    case PipeFmt::kB5G6R5Unorm: return old ? 0x51 : 0x61;
    case PipeFmt::kB5G5R5A1Unorm: return old ? 0x52 : 0x62;
    case PipeFmt::kB4G4R4A4Unorm: return old ? 0x53 : 0x63;
    // 6326 TTXFM RGB332 (datasheet 8A38h); UNVERIFIED on the 300: Mesa sis_reg.h:749 TEXEL_RGB_332_8, sis_texstate.c:58
    case PipeFmt::kB2G3R3Unorm: return old ? 0x40 : 0x50;
    default: return 0;
    }
}

bool target_format(PipeFmt fmt, uint32_t& dst, uint32_t& cpp) {
    switch (fmt) {
    case PipeFmt::kB8G8R8A8Unorm: return dst = uint32_t{sis::kDstArgb8888} << 16, cpp = 4, true;
    case PipeFmt::kB5G6R5Unorm: return dst = uint32_t{sis::kDstRgb565} << 16, cpp = 2, true;
    default: return false;
    }
}

uint32_t pack_pixel(PipeFmt fmt, const float* c) {
    if (fmt != PipeFmt::kB5G6R5Unorm) return pack_constant(c);
    auto f = [](float v, uint32_t max) { return static_cast<uint32_t>(fm::iround(fm::clamp(v, 0.0f, 1.0f) * static_cast<float>(max))); };
    return f(c[0], 31) << 11 | f(c[1], 63) << 5 | f(c[2], 31);
}

bool surface_at(const SisDev* d, const pipe::Surface& s, uint32_t& off, uint32_t& pitch) {
    const uint32_t cpp = pipe::fmt_info(s.fmt).bytes;
    if (s.tiling || s.driver_zs || s.samples > 1 || s.layer || s.mem.vram > UINT32_MAX || !cpp) return false;
    if (s.pitch) {
        off = static_cast<uint32_t>(s.mem.vram), pitch = s.pitch;
    } else if (s.fmt == PipeFmt::kZ16Unorm || s.fmt == PipeFmt::kZ24UnormS8Uint) {
        off = static_cast<uint32_t>(s.mem.vram), pitch = align_to(s.tex_width * cpp, 16);
    } else {
        Layout l;
        if (!l.init(d->gen, s.fmt, s.tex_width, s.tex_height, s.levels) || s.level >= s.levels) return false;
        off = static_cast<uint32_t>(s.mem.vram) + l.off[s.level], pitch = l.pitch[s.level];
    }
    const uint32_t max_pitch = is6326(d) ? k6MaxPitch : kMaxPitch;
    return !(off & 15u) && !(pitch & 3u) && pitch <= max_pitch && pitch >= s.width * cpp && s.width && s.height &&
           s.width <= kMaxDim && s.height <= kMaxDim && uint64_t{off} + uint64_t{s.height - 1} * pitch + s.width * cpp <= d->engine_end;
}

uint32_t blend_src(Gen g, PipeBlendFactor f) {
    const bool old = g == Gen::k6326;
    switch (f) {
    case PipeBlendFactor::kZero: return 0;
    case PipeBlendFactor::kOne: return 1;
    case PipeBlendFactor::kSrcColor: return old ? ~0u : 2;
    case PipeBlendFactor::kOneMinusSrcColor: return old ? ~0u : 3;
    case PipeBlendFactor::kSrcAlpha: return 4;
    case PipeBlendFactor::kOneMinusSrcAlpha: return 5;
    case PipeBlendFactor::kDstAlpha: return 6;
    case PipeBlendFactor::kOneMinusDstAlpha: return 7;
    case PipeBlendFactor::kDstColor: return 8;
    case PipeBlendFactor::kOneMinusDstColor: return 9;
    case PipeBlendFactor::kSrcAlphaSaturate: return 0xa;
    default: return ~0u;
    }
}
uint32_t blend_dst(Gen g, PipeBlendFactor f) {
    const bool old = g == Gen::k6326;
    switch (f) {
    case PipeBlendFactor::kZero: return 0;
    case PipeBlendFactor::kOne: return 1;
    case PipeBlendFactor::kSrcColor: return 2;
    case PipeBlendFactor::kOneMinusSrcColor: return 3;
    case PipeBlendFactor::kSrcAlpha: return 4;
    case PipeBlendFactor::kOneMinusSrcAlpha: return 5;
    case PipeBlendFactor::kDstAlpha: return 6;
    case PipeBlendFactor::kOneMinusDstAlpha: return 7;
    case PipeBlendFactor::kDstColor: return old ? ~0u : 8;
    case PipeBlendFactor::kOneMinusDstColor: return old ? ~0u : 9;
    default: return ~0u;
    }
}
uint32_t blend_src_mask(Gen g) {
    uint32_t m = 0;
    for (uint32_t i = 0; i < 32; ++i) m |= blend_src(g, static_cast<PipeBlendFactor>(i)) != ~0u ? 1u << i : 0u;
    return m;
}
uint32_t blend_dst_mask(Gen g) {
    uint32_t m = 0;
    for (uint32_t i = 0; i < 32; ++i) m |= blend_dst(g, static_cast<PipeBlendFactor>(i)) != ~0u ? 1u << i : 0u;
    return m;
}

namespace {

// Alpha of a texture without alpha is one: its replace is the constant one, its product the other argument
Env no_tex_alpha(Env a, bool has_alpha) {
    if (has_alpha) return a;
    return a == Env::kTex ? Env::kOne : a == Env::kModulate ? Env::kFrag : a;
}

} // namespace

bool env_300(const abi::PipeTexEnv& e, uint32_t unit, uint32_t stage, bool first, bool has_alpha, Stage300& o) {
    const uint32_t* k = kCombine300[stage];
    o = {k[kMCfCs], k[kMAfAs], false, false};
    if (e.shift_rgb || e.shift_a) return false;
    const Env c = classify(static_cast<PipeEnvOp>(e.op_rgb), e.src_rgb, e.operand_rgb, kColor, unit, first);
    Env a = no_tex_alpha(classify(static_cast<PipeEnvOp>(e.op_a), e.src_a, e.operand_a, kAlpha, unit, first), has_alpha);
    // One on the first stage: the vertex alpha, set to one; later stages take the texel alpha of one (unverified)
    if (a == Env::kOne) a = first ? (o.alpha_one = true, Env::kFrag) : Env::kTex;
    switch (c) {
    case Env::kTex: o.color = k[kMCs]; break;
    case Env::kFrag: o.color = k[kMCf]; break;
    case Env::kModulate: break;
    case Env::kDecal: o.color = k[kMDecal]; break;
    case Env::kBlend: o.color = k[kMBlend], o.factor = true; break;
    default: return false;
    }
    switch (a) {
    case Env::kTex: o.alpha = k[kMAs]; break;
    case Env::kFrag: o.alpha = k[kMAf]; break;
    case Env::kModulate: break;
    case Env::kBlend: o.alpha = k[kMABlend], o.factor = true; break;
    default: return false;
    }
    return true;
}

bool env_6326(const abi::PipeTexEnv& e, uint32_t unit, bool has_alpha, uint32_t& blend, bool& alpha_one) {
    blend = k6TbCModulate | k6TbAModulate, alpha_one = false;
    if (e.shift_rgb || e.shift_a) return false;
    const Env c = classify(static_cast<PipeEnvOp>(e.op_rgb), e.src_rgb, e.operand_rgb, kColor, unit, true);
    Env a = no_tex_alpha(classify(static_cast<PipeEnvOp>(e.op_a), e.src_a, e.operand_a, kAlpha, unit, true), has_alpha);
    // Texels without alpha give the fragment alpha (datasheet, Texture Setting Register 2): the vertex alpha set to one
    if (a == Env::kOne) a = Env::kFrag, alpha_one = true;
    uint32_t v = 0;
    switch (c) {
    case Env::kTex: break;
    case Env::kFrag: v |= k6TbCFrag; break;
    case Env::kModulate: v |= k6TbCModulate; break;
    case Env::kDecal: v |= k6TbCDecal; break;
    default: return false;
    }
    switch (a) {
    case Env::kTex: break;
    case Env::kFrag: v |= k6TbAFrag; break;
    case Env::kModulate: v |= k6TbAModulate; break;
    default: return false;
    }
    blend = v;
    return true;
}

namespace {

// Blend factors that read a destination alpha a 565 target does not have: as GL defines it, 1
PipeBlendFactor no_dst_alpha(PipeBlendFactor f, bool src) {
    switch (f) {
    case PipeBlendFactor::kDstAlpha: return PipeBlendFactor::kOne;
    case PipeBlendFactor::kOneMinusDstAlpha: return PipeBlendFactor::kZero;
    case PipeBlendFactor::kSrcAlphaSaturate: return src ? PipeBlendFactor::kZero : f;
    default: return f;
    }
}

// Blending, logic operation and colour mask shared by both: ROP, BlendMode codes and the plane mask
struct Out {
    uint32_t rop = sis::kRopCopy, src = 1, dst = 0, planes = ~0u;
    bool blend = false, masked = false;
};
void output(const FbDev* dev, Gen g, const pipe::State& st, PipeFmt fmt, Out& o) {
    const pipe::Blend& b = st.blend[0];
    const uint32_t channels = fmt == PipeFmt::kB5G6R5Unorm ? 7u : 15u, mask = b.color_mask & channels;
    if (b.logic) {
        o.rop = logic_rop(b.logic_op);
    } else if (b.enable) {
        if (b.eq_rgb != abi::PipeBlendEq::kAdd || b.eq_a != abi::PipeBlendEq::kAdd) note(dev, "blend equation");
        if (b.src_a != b.src_rgb || b.dst_a != b.dst_rgb) note(dev, "separate alpha blending");
        const bool c565 = fmt == PipeFmt::kB5G6R5Unorm;
        const PipeBlendFactor sf = c565 ? no_dst_alpha(b.src_rgb, true) : b.src_rgb, df = c565 ? no_dst_alpha(b.dst_rgb, false) : b.dst_rgb;
        uint32_t s = blend_src(g, sf), d = blend_dst(g, df);
        if (s == ~0u || d == ~0u) note(dev, "blend factor");
        if (s == ~0u) s = 1;
        if (d == ~0u) d = 0;
        o.src = s, o.dst = d, o.blend = s != 1 || d != 0;
    }
    if (mask != channels) o.masked = true, o.planes = plane_mask(fmt, mask);
}

// 1D textures are one row: t repeats it, no border
PipeWrap wrap_of(const pipe::Texture& t, const pipe::Sampler& sm, uint32_t axis) {
    return axis == 1 && t.target == PipeTexTarget::k1D ? PipeWrap::kRepeat : sm.wrap[axis];
}

bool same_stencil(const pipe::Stencil& a, const pipe::Stencil& b) {
    return a.func == b.func && a.fail == b.fail && a.zfail == b.zfail && a.zpass == b.zpass && a.ref == b.ref && a.mask == b.mask &&
           a.writemask == b.writemask;
}

bool swizzled(const pipe::Texture& t) {
    for (uint32_t i = 0; i < 4; ++i)
        if (t.swizzle[i] != abi::kPipeSwzR + i && !(i == 3 && !tex_alpha(t.fmt) && t.swizzle[i] == abi::kPipeSwz1)) return true;
    return false;
}

// Levels the engine selects from: base level up to the largest level of detail; no clamp registers
struct Levels {
    uint32_t base = 0, count = 1, log2w = 0, log2h = 0;
    bool mip = false;
};
bool levels_of(const FbDev* dev, Gen g, const pipe::Texture& t, const pipe::Sampler& sm, Levels& lv) {
    lv.base = t.base_level < t.levels ? t.base_level : t.levels - 1;
    const uint32_t w = fm::max(t.width >> lv.base, 1u), h = fm::max(t.height >> lv.base, 1u);
    lv.log2w = log2_floor(w), lv.log2h = log2_floor(h);
    if (lv.log2w > tex_max_log2(g) || lv.log2h > tex_max_log2(g)) return false;
    lv.mip = sm.mip != abi::PipeMipFilter::kNone && sm.max_lod > 0.0f;
    if (!lv.mip) return true;
    const uint32_t top = t.max_level < t.levels - 1 ? t.max_level : t.levels - 1;
    uint32_t last = top > lv.base ? top : lv.base;
    const float max_lod = sm.max_lod + static_cast<float>(lv.base);
    if (max_lod < static_cast<float>(last)) {
        last = static_cast<uint32_t>(max_lod);
        if (static_cast<float>(last) != max_lod) note(dev, "texture level of detail clamp");
    }
    if (sm.min_lod > 0.0f) note(dev, "texture level of detail clamp");
    lv.count = fm::min(last - lv.base + 1, fm::max(lv.log2w, lv.log2h) + 1);
    return true;
}

} // namespace

bool build_300(SisDev* d, const pipe::State& st, Draw300& c, bool& none) {
    const FbDev* dev = &d->base;
    c = {}, none = false;
    if (!st.ncolor || !st.color[0].valid()) return pipe_decline(*dev, "sis: no colour target");
    const pipe::Surface& cs = st.color[0];
    uint32_t dfmt, cpp, coff, cpitch;
    if (!target_format(cs.fmt, dfmt, cpp) || !surface_at(d, cs, coff, cpitch)) return pipe_decline(*dev, "sis: colour target", static_cast<uint32_t>(cs.fmt));
    const pipe::Fixed& f = *st.ff;
    pipe::Rect r;
    if (!clip_rect(st, cs.width, cs.height, r)) none = true;
    else c.clip_tb = r.y << 13 | (r.y + r.h - 1), c.clip_lr = r.x << 13 | (r.x + r.w - 1);

    uint32_t te = kTeFogPerspective | kTeTexCache | kTeTexPerspective, te2 = kTe2MipBias;
    // Depth and stencil; without a depth buffer stray accesses stay inside the colour buffer
    uint32_t zoff = coff, zpitch = cpitch, zfmt = kZ16, zmask = ~0u;
    const bool zs = st.zs.valid() && (st.ds.depth_test || st.ds.stencil);
    bool s8z24 = false;
    if (zs) {
        if (st.zs.fmt != PipeFmt::kZ16Unorm && st.zs.fmt != PipeFmt::kZ24UnormS8Uint) return pipe_decline(*dev, "sis: depth format", static_cast<uint32_t>(st.zs.fmt));
        if (!surface_at(d, st.zs, zoff, zpitch) || st.zs.width < cs.width || st.zs.height < cs.height) return pipe_decline(*dev, "sis: depth target");
        s8z24 = st.zs.fmt == PipeFmt::kZ24UnormS8Uint;
        zfmt = s8z24 ? kZS8Z24 : kZ16;
    }
    const bool ztest = zs && st.ds.depth_test, zflag = ztest && st.ds.depth_write;
    const bool stencil = st.ds.stencil && st.zs.valid();
    if (st.ds.stencil && !(s8z24 && zs)) note(dev, "stencil");
    if (ztest) te |= kTeZTest;
    uint32_t swmask = 0;
    if (stencil && s8z24) {
        const pipe::Stencil& s = st.ds.front;
        if (!same_stencil(s, st.ds.back)) note(dev, "two-sided stencil");
        swmask = s.writemask;
        te |= kTeStencilBuffer | kTeStencilTest | kTeStencilWrite;
        c.r[kCStencilSet] = s.mask | uint32_t{s.ref} << 8 | sis::compare_code(static_cast<uint32_t>(s.func)) << 24 | kStencil8;
        c.r[kCStencilSet2] = zpitch >> 2 | static_cast<uint32_t>(s.zpass) << 12 | static_cast<uint32_t>(s.zfail) << 16 |
                             static_cast<uint32_t>(s.fail) << 20 | uint32_t{s.writemask} << 24;
    } else {
        c.r[kCStencilSet2] = zpitch >> 2;
        c.r[kCStencilSet] = kStencil8;
    }
    // Depth writes keep the interleaved stencil unless it is written (sisUpdateDepthMask)
    if (zflag || swmask) {
        te |= kTeZWrite;
        if (s8z24 && (!zflag || swmask != 0xff)) te2 |= kTe2ZMask, zmask = swmask << 24 | (zflag ? 0x00ffffffu : 0u);
    }
    c.r[kCZSet] = (ztest ? sis::compare_code(static_cast<uint32_t>(st.ds.depth_func)) : 7u) << 16 | zfmt | zpitch >> 2;
    c.r[kCZMask] = zmask;
    c.r[kCZAddr] = zoff >> 2;

    if (f.alpha_func != PipeCompare::kAlways) {
        te |= kTeAlphaTest;
        c.r[kCAlphaSet] = unorm8(f.alpha_ref) << 16 | sis::compare_code(static_cast<uint32_t>(f.alpha_func)) << 24;
    }
    Out o;
    output(dev, d->gen, st, cs.fmt, o);
    if (o.blend) te |= kTeBlend;
    if (o.masked) te2 |= kTe2AlphaMask | kTe2ColorMask;
    c.r[kCBlend] = o.src | o.dst << 4;
    c.r[kCDstSet] = o.rop << 24 | dfmt | cpitch >> 2;
    c.r[kCDstMask] = o.planes;
    c.r[kCDstAddr] = coff >> 1;
    if (st.rs.flags & abi::kPipeRsPolyStipple) note(dev, "polygon stipple");

    if (f.fog != abi::PipeFog::kOff) {
        te |= kTeFog, c.fs = true;
        c.r[kCFogSet] = kFogVertex | unorm8(f.fog_color[0]) << 16 | unorm8(f.fog_color[1]) << 8 | unorm8(f.fog_color[2]);
    }
    if (pipe::color_sum(f)) te |= kTeSpecular, c.fs = true;

    // Texture stages: the enabled units in order, a lone unit 1 on stage 0 like the DRI1 driver
    const uint32_t* k0 = kCombine300[0];
    const uint32_t* k1 = kCombine300[1];
    c.r[kCTexColor0] = k0[kMCf], c.r[kCTexAlpha0] = k0[kMAf], c.r[kCTexColor1] = k1[kMCf], c.r[kCTexAlpha1] = k1[kMAf];
    uint32_t units = tnl::tex_units(st);
    bool factor = false;
    for (uint32_t u = 0; u < abi::kPipeFixedUnits && units; ++u) {
        if (!(units >> u & 1)) continue;
        units &= ~(1u << u);
        if (c.stages == 2) {
            note(dev, "texture units");
            break;
        }
        const pipe::TexBinding& tb = st.tex[1][u];
        const pipe::Texture& t = tb.tex;
        const pipe::Sampler& sm = tb.samp;
        const uint32_t fmt = texel_format(d->gen, t.fmt);
        Levels lv;
        Layout l;
        if (!fmt || (t.target != PipeTexTarget::k2D && t.target != PipeTexTarget::k1D) || !t.driver_layout ||
            !l.init(d->gen, t.fmt, t.width, t.height, t.levels) || !levels_of(dev, d->gen, t, sm, lv) || t.mem.vram + l.off[t.levels] > d->engine_end)
            return pipe_decline(*dev, "sis: texture", static_cast<uint32_t>(t.fmt));
        if (swizzled(t)) note(dev, "texture swizzle");
        const uint32_t s = c.stages++;
        Stage300 env;
        if (!env_300(f.unit[u].env, u, s, s == 0, tex_alpha(t.fmt), env)) note(dev, "texture environment");
        c.alpha_one |= env.alpha_one;
        const uint32_t env_color = pack_constant(f.unit[u].env.constant);
        if (env.factor) {
            if (factor && c.r[kCTexFactor] != env_color) note(dev, "two texture environment colours");
            factor = true, c.r[kCTexFactor] = env_color;
        }
        c.r[s ? kCTexColor1 : kCTexColor0] = env.color, c.r[s ? kCTexAlpha1 : kCTexAlpha0] = env.alpha;
        c.unit[s] = u;

        Tex300& x = c.tex[s];
        x.levels = lv.count;
        uint32_t wrap = 0;
        const bool nearest = sm.mag == abi::PipeFilter::kNearest && tnl::min_filter(sm) == abi::PipeFilter::kNearest;
        for (uint32_t i = 0; i < 2; ++i) {
            const bool v = i == 1;
            switch (wrap_of(t, sm, i)) {
            case PipeWrap::kRepeat: wrap |= v ? kTsWrapV : kTsWrapU; break;
            case PipeWrap::kMirroredRepeat: wrap |= v ? kTsMirrorV : kTsMirrorU; break;
            case PipeWrap::kClampToBorder: wrap |= v ? kTsBorderV : kTsBorderU; break;
            case PipeWrap::kClamp:
                if (!nearest) note(dev, "GL_CLAMP with a linear filter");
                wrap |= v ? kTsClampV : kTsClampU;
                break;
            case PipeWrap::kMirrorClampToEdge: note(dev, "mirrored texture clamp"); [[fallthrough]];
            default: wrap |= v ? kTsClampV : kTsClampU; break;
            }
        }
        x.set = fmt << 24 | wrap | (lv.count - 1) << 8 | lv.log2w << 4 | lv.log2h;
        uint32_t mip = sm.mag == abi::PipeFilter::kLinear ? kTmMagLinear : 0u;
        const bool lin = tnl::min_filter(sm) == abi::PipeFilter::kLinear;
        if (lv.count > 1) mip |= sm.mip == abi::PipeMipFilter::kLinear ? (lin ? kTmLml : kTmNml) : (lin ? kTmLmn : kTmNmn);
        else if (lin) mip |= kTmLinear;
        const int32_t bias = static_cast<int32_t>(fm::clamp(sm.lod_bias * 32.0f, -128.0f, 127.0f));
        x.mip = mip | (static_cast<uint32_t>(bias) << 4 & kTmBias);
        float bc[4];
        pipe::fmt_border(t.fmt, sm.border, bc);
        x.border = pack_constant(bc);
        for (uint32_t i = 0; i < kTexLevels; ++i) {
            const uint32_t lvl = lv.base + (i < lv.count ? i : lv.count - 1);
            x.addr[i] = static_cast<uint32_t>(t.mem.vram) + l.off[lvl];
            x.pitch[i] = tex_pitch_300(l.pitch[lvl]);
        }
    }
    if (c.stages) te |= kTeTexture | c.stages << 12, c.w = true;
    c.r[kCTEnable] = te, c.r[kCTEnable2] = te2;
    return true;
}

bool build_6326(SisDev* d, const pipe::State& st, Draw6326& c, bool& none) {
    const FbDev* dev = &d->base;
    c = {}, none = false;
    if (!st.ncolor || !st.color[0].valid()) return pipe_decline(*dev, "sis: no colour target");
    const pipe::Surface& cs = st.color[0];
    uint32_t dfmt, cpp, coff, cpitch;
    if (!target_format(cs.fmt, dfmt, cpp) || !surface_at(d, cs, coff, cpitch)) return pipe_decline(*dev, "sis: colour target", static_cast<uint32_t>(cs.fmt));
    const pipe::Fixed& f = *st.ff;
    pipe::Rect r;
    if (!clip_rect(st, cs.width, cs.height, r)) none = true;
    else c.clip_tb = r.y << 13 | (r.y + r.h - 1), c.clip_lr = r.x << 13 | (r.x + r.w - 1);

    // Setup is always on: the engine draws nothing without it
    uint32_t te = k6TeSetup;
    uint32_t zoff = coff, zpitch = cpitch;
    const bool ztest = st.zs.valid() && st.ds.depth_test;
    if (ztest) {
        if (st.zs.fmt != PipeFmt::kZ16Unorm) return pipe_decline(*dev, "sis: 6326 depth format", static_cast<uint32_t>(st.zs.fmt));
        if (!surface_at(d, st.zs, zoff, zpitch) || st.zs.width < cs.width || st.zs.height < cs.height) return pipe_decline(*dev, "sis: depth target");
        te |= k6TeZTest | (st.ds.depth_write ? k6TeZWrite : 0u);
    }
    if (st.ds.stencil) note(dev, "stencil");
    c.r[k6CZSet] = (ztest ? sis::compare_code(static_cast<uint32_t>(st.ds.depth_func)) : 7u) << 16 | k6Z16 | zpitch;
    c.r[k6CZAddr] = zoff;
    c.r[k6CAlphaAddr] = coff;
    if (f.alpha_func != PipeCompare::kAlways) {
        te |= k6TeAlphaTest;
        c.r[k6CAlphaSet] = unorm8(f.alpha_ref) << 16 | sis::compare_code(static_cast<uint32_t>(f.alpha_func)) << 24;
    }
    Out o;
    output(dev, d->gen, st, cs.fmt, o);
    if (o.masked && !(st.blend[0].color_mask & (cs.fmt == PipeFmt::kB5G6R5Unorm ? 7u : 15u))) o.rop = 0xa; // nothing: NOOP
    else if (o.masked) note(dev, "colour mask");
    if (o.blend) te |= k6TeBlend;
    c.r[k6CBlend] = o.src << 24 | o.dst << 28;
    c.r[k6CDstSet] = o.rop << 24 | dfmt | cpitch;
    c.r[k6CDstAddr] = coff;
    if (st.rs.flags & abi::kPipeRsPolyStipple) note(dev, "polygon stipple");
    if (f.fog != abi::PipeFog::kOff) {
        te |= k6TeFog, c.fs = true;
        c.r[k6CFogSet] = k6FogVertex | unorm8(f.fog_color[0]) << 16 | unorm8(f.fog_color[1]) << 8 | unorm8(f.fog_color[2]);
    }
    if (pipe::color_sum(f)) te |= k6TeSpecular, c.fs = true;

    uint32_t units = tnl::tex_units(st);
    if (units) {
        const uint32_t u = static_cast<uint32_t>(__builtin_ctz(units));
        if (units & ~(1u << u)) note(dev, "texture units");
        const pipe::TexBinding& tb = st.tex[1][u];
        const pipe::Texture& t = tb.tex;
        const pipe::Sampler& sm = tb.samp;
        const uint32_t fmt = texel_format(d->gen, t.fmt);
        Levels lv;
        Layout l;
        if (!fmt || (t.target != PipeTexTarget::k2D && t.target != PipeTexTarget::k1D) || !t.driver_layout ||
            !l.init(d->gen, t.fmt, t.width, t.height, t.levels) || !levels_of(dev, d->gen, t, sm, lv) || t.mem.vram + l.off[t.levels] > d->engine_end)
            return pipe_decline(*dev, "sis: texture", static_cast<uint32_t>(t.fmt));
        if (swizzled(t)) note(dev, "texture swizzle");
        if (sm.lod_bias != 0.0f && lv.count > 1) note(dev, "texture level of detail bias");
        Tex6326& x = c.tex;
        if (!env_6326(f.unit[u].env, u, tex_alpha(t.fmt), x.blend, c.alpha_one)) note(dev, "texture environment");
        x.levels = lv.count;
        uint32_t wrap = 0;
        bool edge = false, border = false;
        const bool nearest = sm.mag == abi::PipeFilter::kNearest && tnl::min_filter(sm) == abi::PipeFilter::kNearest;
        for (uint32_t i = 0; i < 2; ++i) {
            switch (wrap_of(t, sm, i)) {
            case PipeWrap::kRepeat: wrap |= i ? k6TsWrapV : k6TsWrapU; break;
            case PipeWrap::kMirroredRepeat: wrap |= i ? k6TsMirrorV : k6TsMirrorU; break;
            case PipeWrap::kClampToBorder: wrap |= i ? k6TsClampV : k6TsClampU, border = true; break;
            case PipeWrap::kClamp:
                if (!nearest) note(dev, "GL_CLAMP with a linear filter");
                wrap |= i ? k6TsClampV : k6TsClampU, edge = true;
                break;
            case PipeWrap::kMirrorClampToEdge: note(dev, "mirrored texture clamp"); [[fallthrough]];
            default: wrap |= i ? k6TsClampV : k6TsClampU, edge = true; break;
            }
        }
        // One border bit for both axes
        if (edge && border) note(dev, "edge and border clamps of one texture");
        if (border) wrap |= k6TsBorder;
        const bool lin = tnl::min_filter(sm) == abi::PipeFilter::kLinear;
        const uint32_t min = lv.count > 1 ? (sm.mip == abi::PipeMipFilter::kLinear ? (lin ? 5u : 3u) : (lin ? 4u : 2u)) : (lin ? 1u : 0u);
        x.set = fmt << 24 | wrap | (lv.count - 1) << 8 | (sm.mag == abi::PipeFilter::kLinear ? k6TsMagLinear : 0u) | min;
        x.size = lv.log2w << 28 | lv.log2h << 24;
        x.border = pack_constant(sm.border) | (tex_alpha(t.fmt) ? 0u : 0xff000000u); // RGB: alpha 1
        for (uint32_t i = 0; i < k6TexLevels; ++i) {
            const uint32_t lvl = lv.base + (i < lv.count ? i : lv.count - 1);
            x.addr[i] = static_cast<uint32_t>(t.mem.vram) + l.off[lvl];
            x.pitch[i] = (log2_floor(l.pitch[lvl]) - 2) << k6TexPitchShift;
        }
        // The large texture cache like Utah-GLX and the DRI1 driver
        te |= k6TeTexture | k6TeTexCache | k6TeLargeCache | k6TeTexPersp;
        c.textured = c.w = true, c.unit = u;
    }
    c.r[k6CTEnable] = te;
    return true;
}

} // namespace fb::sis300
