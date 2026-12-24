// ati-mach64: fixed-function triangles of the shared T&L layer, clears, textures and blits (Mesa mach64, mesa-remeber DRM)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/ati-mach64/mach64_internal.h"

namespace fb::mach64 {

namespace {

// The state a draw loads, in the order it goes out: the texture group, then the context (mesa-remeber mach64_emit_state)
enum Reg : uint32_t {
    kScale3d, kPixWidth, kTexSizePitch, kTexCntl, kTexOff, kSecOff = kTexOff + kTexLevels, kDstOff, kZOff, kZCntlR,
    kAlphaTst, kFogClr, kWriteMask, kSetup, kMix, kSrc, kClrCmp, kDstCntlR, kScLr, kScTb, kRegs
};
static_assert(kRegs <= kStateRegs);

struct Draw {
    uint32_t r[kRegs] = {};
    bool tex = false;
    uint32_t vertsize = 3; // dwords per vertex: 3 Z ARGB XY, 4 with SPEC, 7 with a texture, 10 with two
    uint32_t prim = 0, sec = 0;
    bool spec_rgb = false;
};

constexpr float kCoordMax = 4095.0f;

// First pixel of a surface and its pitch in pixels
bool surface(const FbDev* dev, const pipe::Surface& s, uint32_t& off, uint32_t& pitch_px) {
    const uint32_t cpp = pipe::fmt_info(s.fmt).bytes;
    if (!cpp) return false;
    if (s.pitch) {
        if (s.pitch % cpp) return false;
        off = static_cast<uint32_t>(s.mem.vram), pitch_px = s.pitch / cpp;
    } else {
        pipe::Texture t;
        t.target = s.target, t.fmt = s.fmt, t.width = s.tex_width, t.height = s.tex_height, t.levels = s.levels;
        off = static_cast<uint32_t>(s.mem.vram) + packed_level_offset(t, s.level), pitch_px = mip_dim(t.width, s.level);
    }
    return !(off & 7u) && pitch_px && !(pitch_px & 7u) && pitch_px <= kMaxPitch && s.height <= kMaxHeight && s.width <= pitch_px &&
           off + uint64_t{pitch_px} * s.height * cpp <= dev->vram_bytes;
}

// Written destination alpha: the engine stores one of its factors, it does not blend alpha
uint32_t alpha_dst(const FbDev* dev, const pipe::Blend& b, bool blend, bool one) {
    using F = abi::PipeBlendFactor;
    if (!blend || (b.src_a == F::kOne && b.dst_a == F::kZero)) return one ? kAlphaDstOne : kAlphaDstSrc;
    if (b.src_a == F::kZero && b.dst_a == F::kOne) return kAlphaDstDst;
    if (b.src_a == F::kZero && b.dst_a == F::kZero) return kAlphaDstZero;
    note(dev, "blended destination alpha");
    return kAlphaDstSrc;
}

bool clamped(abi::PipeWrap w) { return w != abi::PipeWrap::kRepeat; }

// Filters of a unit with the LOD clamps applied: only magnification at a largest LOD of 0, only minification above 0
struct Filters {
    bool mip = false, mip_lin = false, min_lin = false, mag_lin = false;
};

// TEX_n_OFF holds the level whose larger side is 2^n; the engine samples the chain down to 1x1 or the base level only.
// Returns the address of the base level.
uint32_t texture_regs(const FbDev* dev, const pipe::TexBinding& tb, bool primary, uint32_t* off, uint32_t& size_pitch, Filters& f) {
    const pipe::Texture& t = tb.tex;
    const pipe::Sampler& s = tb.samp;
    const uint32_t base = t.base_level < t.levels ? t.base_level : t.levels - 1u;
    const uint32_t lw = log2_floor(mip_dim(t.width, base)), lh = log2_floor(mip_dim(t.height, base)), max_log2 = lw > lh ? lw : lh;
    const uint32_t last = t.max_level < t.levels - 1u ? t.max_level : t.levels - 1u;
    const uint32_t have = last >= base ? last - base + 1u : 1u;
    f.min_lin = s.min == abi::PipeFilter::kLinear, f.mag_lin = s.mag == abi::PipeFilter::kLinear;
    f.mip_lin = s.mip == abi::PipeMipFilter::kLinear;
    bool mip = s.mip != abi::PipeMipFilter::kNone && max_log2;
    if (s.max_lod <= 0.0f) mip = false, f.min_lin = f.mag_lin;
    else if (s.min_lod > 0.0f && !mip) f.mag_lin = f.min_lin;
    if (!primary && mip) note(dev, "mipmaps of the second texture"), mip = false;
    if (mip && (have < max_log2 + 1u || s.min_lod > 0.0f || s.max_lod < static_cast<float>(max_log2))) {
        note(dev, "mipmaps without the whole chain or with LOD clamps");
        mip = false;
    }
    f.mip = mip;
    if (s.lod_bias != 0.0f) note(dev, "LOD bias");
    for (uint32_t i = 0; i < 4; ++i)
        if (t.swizzle[i] != i) note(dev, "texture swizzle");
    for (uint32_t i = 0; i < 2; ++i)
        if (s.wrap[i] != abi::PipeWrap::kRepeat && s.wrap[i] != abi::PipeWrap::kClampToEdge && s.wrap[i] != abi::PipeWrap::kClamp)
            note(dev, "texture wrap mode");
        else if (s.wrap[i] == abi::PipeWrap::kClamp && (f.min_lin || f.mag_lin))
            note(dev, "GL_CLAMP with linear filtering"); // the edge without the border colour
    size_pitch = lw | max_log2 << 4 | lh << 8;
    const uint32_t at = static_cast<uint32_t>(t.mem.vram);
    for (uint32_t i = 0; off && i < kTexLevels; ++i) {
        const uint32_t level = i > max_log2 ? 0u : max_log2 - i;
        off[i] = at + packed_level_offset(t, base + (mip ? level : 0u));
    }
    return at + packed_level_offset(t, base);
}

// False: nothing to draw, or with `failed` set nothing the hardware can do
bool prepare(Mach64Dev* m, const pipe::State& st, const tnl::Batch& b, Draw& d, bool& failed) {
    const FbDev* dev = &m->base;
    const pipe::Surface &zs = st.zs, none{}, &color = st.ncolor ? st.color[0] : none;
    const pipe::Fixed& ff = *st.ff;
    failed = true;
    uint32_t coff = 0, cpitch = 0, zoff = 0, zpitch = 0, cfmt = kPix565;
    if (!color.valid() && !zs.valid()) return pipe_decline(*dev, "draw: no target");
    if (zs.valid() && (zs.fmt != PipeFmt::kZ16Unorm || !surface(dev, zs, zoff, zpitch))) return pipe_decline(*dev, "draw: depth buffer", zs.width);
    if (color.valid()) {
        cfmt = dst_format(color.fmt);
        if (!cfmt) return pipe_decline(*dev, "draw: colour format", static_cast<uint32_t>(color.fmt));
        if (!surface(dev, color, coff, cpitch)) return pipe_decline(*dev, "draw: colour buffer", color.width);
    } else {
        coff = zoff, cpitch = zpitch; // depth only: the depth buffer in its place, no planes written
    }
    uint32_t w = color.valid() ? color.width : zs.width, h = color.valid() ? color.height : zs.height;
    if (color.valid() && zs.valid()) w = w < zs.width ? w : zs.width, h = h < zs.height ? h : zs.height;
    pipe::Rect clip;
    failed = false;
    if (!clip_rect(st, w, h, clip)) return false;
    if (b.fill && (st.rs.flags & abi::kPipeRsPolyStipple)) note(dev, "polygon stipple");
    if (st.ds.stencil) note(dev, "stencil");

    uint32_t* r = d.r;
    const pipe::Blend& bl = st.blend[0];
    const bool fog = ff.fog != abi::PipeFog::kOff, has_alpha = color.valid() && fmt_alpha(color.fmt), blend = color.valid() && bl.enable;
    // ROUND_EN instead of Mesa's dither at 16 bpp: the pipe state has no dither
    uint32_t scale = kScaleDynamicRange | kDither2d | kDitherReset | kRoundEn | kBilinearMag | kTexLinear | kMipDisable | kLightModulate;
    if (color.valid() && bl.logic && bl.logic_op != abi::PipeLogicOp::kCopy) note(dev, "logic op");
    if (blend) {
        uint32_t s = blend_src(bl.src_rgb), t = blend_dst(bl.dst_rgb);
        if (!has_alpha) { // a destination alpha of one
            using F = abi::PipeBlendFactor;
            if (bl.src_rgb == F::kDstAlpha) s = 1;
            else if (bl.src_rgb == F::kOneMinusDstAlpha || bl.src_rgb == F::kSrcAlphaSaturate) s = 0;
            if (bl.dst_rgb == F::kDstAlpha) t = 1;
            else if (bl.dst_rgb == F::kOneMinusDstAlpha) t = 0;
        }
        if (bl.eq_rgb != abi::PipeBlendEq::kAdd) note(dev, "blend equation");
        if (s == 0xffu || t == 0xffu) note(dev, "blend factor"), s = s == 0xffu ? 1u : s, t = t == 0xffu ? 0u : t;
        if (fog) note(dev, "fog with blending"); // one or the other: Mesa keeps the blend
        scale |= kAlphaFogBlend | s << kBlendSrcShift | t << kBlendDstShift;
        if (bl.src_rgb == abi::PipeBlendFactor::kSrcAlphaSaturate && has_alpha) scale |= kBlendSat;
    } else if (fog) {
        // the fog colour is the destination, the fog factor the source alpha (Utah-GLX)
        scale |= kAlphaFogFog | 4u << kBlendSrcShift | 5u << kBlendDstShift;
        if (has_alpha) note(dev, "fog on a target with alpha");
    } else {
        scale |= 1u << kBlendSrcShift;
    }
    uint32_t mask = color.valid() ? plane_mask(color.fmt, bl.color_mask) : 0u;
    if (blend && mask != plane_mask(color.fmt, 15u)) note(dev, "colour mask with blending"), mask = plane_mask(color.fmt, 15u);

    // textures: the first unit is the primary one, a second composites into it
    const uint32_t units = tnl::tex_units(st);
    uint32_t list[2] = {}, n = 0;
    for (uint32_t u = 0; u < abi::kPipeFixedUnits; ++u) {
        if (!(units >> u & 1u)) continue;
        const pipe::Texture& t = st.tex[1][u].tex;
        if (!texture_ok(t) || (t.mem.vram & 7u) || t.mem.vram + packed_level_offset(t, t.levels) > dev->vram_bytes) {
            note(dev, "texture of this size or format");
            continue;
        }
        if (n == 2) {
            note(dev, "a third texture unit");
            break;
        }
        list[n++] = u;
    }
    Combine c;
    if (n == 2) {
        const pipe::Texture &t0 = st.tex[1][list[0]].tex, &t1 = st.tex[1][list[1]].tex;
        c = combine_two(ff.unit[list[0]].env, ff.unit[list[1]].env, list[0], list[1], fmt_alpha(t0.fmt), fmt_alpha(t1.fmt));
    } else if (n == 1) {
        c = combine_one(ff.unit[list[0]].env, list[0], fmt_alpha(st.tex[1][list[0]].tex.fmt));
    }
    if (n && !c.exact) note(dev, "texture environment");
    // an alpha of one is written to the target; the alpha test, fog and blending see the fragment's
    const bool alpha_one = n && c.alpha_one;
    if (alpha_one) {
        using F = abi::PipeBlendFactor;
        auto src_alpha = [](F f) { return f == F::kSrcAlpha || f == F::kOneMinusSrcAlpha || f == F::kSrcAlphaSaturate; };
        if (ff.alpha_func != abi::PipeCompare::kAlways || fog || (blend && (src_alpha(bl.src_rgb) || src_alpha(bl.dst_rgb))))
            note(dev, "alpha of a texture without alpha");
    }
    if (n && !c.active) n = 0;
    uint32_t tex0 = cfmt, tex1 = cfmt;
    if (n) {
        const pipe::TexBinding& p = st.tex[1][list[0]];
        Filters f;
        uint32_t sp = 0;
        const uint32_t base = texture_regs(dev, p, true, r + kTexOff, sp, f);
        tex0 = tex_format(p.tex.fmt);
        scale &= ~(kMipDisable | kTexBlendMask | kBilinearMag | (3u << 22) | (3u << 6));
        scale |= kFcnTexture | c.light | (f.mip ? 0u : kMipDisable) | (f.mag_lin ? kBilinearMag : 0u);
        // compositing takes the trilinear blend: the primary texture filters bilinear from the nearest level
        if (n == 2 && f.mip && f.mip_lin) note(dev, "blend between mipmap levels with two textures");
        if (n == 2 && !f.min_lin) note(dev, "nearest minification with two textures");
        if (n != 2 && f.mip && f.mip_lin && !f.min_lin) note(dev, "nearest filter blended between mipmap levels");
        if (n == 2) scale |= kTexTrilinear | kTexCacheSplit;
        else if (f.mip && f.mip_lin) scale |= kTexTrilinear;
        else if (f.min_lin) scale |= kTexLinear;
        if (c.alpha_tex && fog) note(dev, "texture alpha with fog");
        else if (c.alpha_tex) scale |= kTexAlphaEn;
        uint32_t tc = kCompModulate | kCacheFlush | kCacheSize4k;
        if (clamped(p.samp.wrap[0])) tc |= kClampS;
        if (clamped(p.samp.wrap[1])) tc |= kClampT;
        r[kTexSizePitch] = sp, r[kSecOff] = base;
        if (n == 2) {
            const pipe::TexBinding& q = st.tex[1][list[1]];
            uint32_t sp1 = 0;
            Filters f1;
            r[kSecOff] = texture_regs(dev, q, false, nullptr, sp1, f1);
            r[kTexSizePitch] |= sp1 << 16;
            tex1 = tex_format(q.tex.fmt);
            tc |= kComposite | kSecondaryStw;
            if (f1.min_lin) tc |= kCompBlendBilinear;
            if (f1.mag_lin) tc |= kCompFilterBilinear;
            if (fmt_alpha(q.tex.fmt)) tc |= kCompAlpha;
            if (clamped(q.samp.wrap[0])) tc |= kSecClampS;
            if (clamped(q.samp.wrap[1])) tc |= kSecClampT;
        }
        r[kTexCntl] = tc;
        d.tex = true, d.prim = list[0], d.sec = list[1];
    } else {
        scale = (scale & ~(3u << 6)) | kFcnShade;
    }
    const bool spec = pipe::color_sum(ff);
    d.vertsize = n == 2 ? 10u : n == 1 ? 7u : spec || fog ? 4u : 3u;
    d.spec_rgb = spec;
    r[kScale3d] = scale;
    r[kPixWidth] = pix_width(cfmt, tex1, tex0);

    r[kDstOff] = off_pitch(coff, cpitch);
    r[kZOff] = zs.valid() ? off_pitch(zoff, zpitch) : r[kDstOff];
    if (zs.valid() && st.ds.depth_test) r[kZCntlR] = kZEn | compare(st.ds.depth_func) << 4 | (st.ds.depth_write ? kZMaskEn : 0u);
    r[kAlphaTst] = alpha_dst(dev, bl, blend && has_alpha, alpha_one) | (spec ? kSpecularEn : 0u);
    if (ff.alpha_func != abi::PipeCompare::kAlways) r[kAlphaTst] |= kAlphaTestEn | compare(ff.alpha_func) << 4 | unorm8(ff.alpha_ref) << 16;
    else r[kAlphaTst] |= 7u << 4;
    r[kFogClr] = pack_constant(ff.fog_color) & 0xffffffu;
    r[kWriteMask] = mask;
    r[kMix] = kMixS << 16 | kMixS;
    r[kSrc] = kBkgdSrc3d | kFrgdSrc3d | kMonoSrcOne;
    r[kDstCntlR] = kDstXLtoR | kDstYTtoB;
    r[kScLr] = (clip.x + clip.w - 1u) << 16 | clip.x;
    r[kScTb] = (clip.y + clip.h - 1u) << 16 | clip.y;
    return true;
}

// Sends the state the card does not have
void load(Mach64Dev* m, const Draw& d) {
    if (m->ctx_valid && !__builtin_memcmp(m->ctx, d.r, sizeof(d.r))) return;
    const uint32_t* r = d.r;
    emit(m, kRegScale3dCntl, r[kScale3d]);
    emit(m, kRegDpPixWidth, r[kPixWidth]);
    if (d.tex) {
        emit(m, kRegTexSizePitch, r[kTexSizePitch]);
        emit(m, kRegTexCntl, r[kTexCntl]);
        uint32_t* p = emit_regs(m, kRegTex0Off, kTexLevels);
        for (uint32_t i = 0; i < kTexLevels; ++i) p[i] = abi::cpu_to_le32(r[kTexOff + i]);
        emit(m, kRegSecondaryTexOff, r[kSecOff]);
    } else {
        emit(m, kRegTexCntl, 0);
    }
    emit(m, kRegDstOffPitch, r[kDstOff]);
    emit(m, kRegZOffPitch, r[kZOff]);
    emit(m, kRegZCntl, r[kZCntlR]);
    emit(m, kRegAlphaTstCntl, r[kAlphaTst]);
    emit(m, kRegDpFogClr, r[kFogClr]);
    emit(m, kRegDpWriteMask, r[kWriteMask]);
    emit(m, kRegSetupCntl, r[kSetup]);
    emit(m, kRegDpMix, r[kMix]);
    emit(m, kRegDpSrc, r[kSrc]);
    emit(m, kRegClrCmpCntl, r[kClrCmp]);
    emit(m, kRegDstCntl, r[kDstCntlR]);
    emit(m, kRegScLeftRight, r[kScLr]);
    emit(m, kRegScTopBottom, r[kScTb]);
    __builtin_memcpy(m->ctx, d.r, sizeof(d.r));
    m->ctx_valid = true;
}

struct Packed {
    uint32_t v[10]; // secS secT secW S T W SPEC Z ARGB XY
    int32_t x, y;   // quarter pixels
};

void pack(const Draw& d, const tnl::Batch& b, uint32_t i, Packed& p) {
    const tnl::Vertex& v = b.vertex(i);
    // S and T divided by q, W multiplied: the engine interpolates S * W and W (Mesa mach64_native_vbtmp.h)
    auto stw = [&](uint32_t unit, uint32_t* o) {
        const float* t = b.tex(i, unit);
        const float q = t[3] != 0.0f ? t[3] : 1.0f;
        o[0] = fm::bits(t[0] / q), o[1] = fm::bits(t[1] / q), o[2] = fm::bits(v.rhw * q);
    };
    if (d.vertsize == 10u) stw(d.sec, p.v);
    if (d.vertsize >= 7u) stw(d.prim, p.v + 3);
    p.v[6] = (d.spec_rgb ? v.spec & 0xffffffu : 0u) | (v.spec & 0xff000000u);
    p.v[7] = static_cast<uint32_t>(fm::clamp(v.z, 0.0f, 1.0f) * kZScale) << 15;
    p.v[8] = v.argb;
    p.x = fm::ifloor((v.x + kSubpixel) * 4.0f), p.y = fm::ifloor((v.y + kSubpixel) * 4.0f);
    p.v[9] = static_cast<uint32_t>(p.x) << 16 | (static_cast<uint32_t>(p.y) & 0xffffu);
}

// One vertex into slot n (1..3) of the setup engine; with ooa the header reaches ONE_OVER_AREA, which starts the triangle
uint32_t* put_vertex(uint32_t* o, const Draw& d, const Packed& p, uint32_t n, bool ooa) {
    static constexpr uint32_t kSec[3] = {kRegVertex1SecS, kRegVertex2SecS, kRegVertex3SecS};
    static constexpr uint32_t kS[3] = {kRegVertex1S, kRegVertex2S, kRegVertex3S};
    uint32_t s = d.vertsize;
    const uint32_t* src = p.v + 10u - s;
    if (s > 7u) {
        *o++ = abi::cpu_to_le32(2u << 16 | dmareg(kSec[n - 1u]));
        for (uint32_t k = 0; k < 3u; ++k) *o++ = abi::cpu_to_le32(*src++);
        s -= 3u;
    }
    const uint32_t xy = dmareg(kS[n - 1u] + 6u * 4u); // S T W SPEC Z ARGB X_Y
    *o++ = abi::cpu_to_le32((s - 1u + (ooa ? 1u : 0u)) << 16 | (xy - (s - 1u)));
    for (uint32_t k = 0; k < s; ++k) *o++ = abi::cpu_to_le32(*src++);
    return o;
}

uint64_t pipe_tex_size(FbDev*, const pipe::Texture& t) {
    const bool flat = t.target == PipeTexTarget::k2D || t.target == PipeTexTarget::k1D;
    if (!flat || t.depth != 1 || t.samples > 1 || t.width > kMaxPitch || t.height > kMaxHeight) return 0;
    if (!tex_format(t.fmt) && t.fmt != PipeFmt::kZ16Unorm) return 0;
    if (texture_ok(t)) return packed_level_offset(t, t.levels);
    return t.levels == 1 ? packed_level_offset(t, 1) : 0; // other sizes are render targets only
}

bool tex_rows(Mach64Dev* m, const pipe::Texture& t, uint32_t level, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint8_t* data, bool write) {
    const uint32_t cpp = pipe::fmt_info(t.fmt).bytes, pitch = mip_dim(t.width, level) * cpp, row = w * cpp;
    const uint64_t at = t.mem.vram + packed_level_offset(t, level);
    if (!h || !w) return true;
    if (at + uint64_t{y + h - 1u} * pitch + x * cpp + row > m->base.vram_bytes) return false;
    for (uint32_t j = 0; j < h; ++j, data += row) vram_bytes(m, static_cast<uint32_t>(at + uint64_t{y + j} * pitch + x * cpp), data, row, write);
    return true;
}

bool pipe_tex_write(FbDev* self, const pipe::Texture& t, uint32_t level, uint32_t, uint32_t x, uint32_t y, uint32_t w, uint32_t h, const void* data) {
    auto* m = reinterpret_cast<Mach64Dev*>(self);
    hw_wait_idle(self);
    m->ctx_valid = false; // the next draw flushes the texture cache
    return tex_rows(m, t, level, x, y, w, h, const_cast<uint8_t*>(static_cast<const uint8_t*>(data)), true);
}

bool pipe_tex_read(FbDev* self, const pipe::Texture& t, uint32_t level, uint32_t, uint32_t x, uint32_t y, uint32_t w, uint32_t h, void* data) {
    hw_wait_idle(self);
    return tex_rows(reinterpret_cast<Mach64Dev*>(self), t, level, x, y, w, h, static_cast<uint8_t*>(data), false);
}

// Copies of one format and size; gpu-srv does the others on the CPU
bool pipe_blit(FbDev* self, const pipe::Surface& ds, const pipe::Rect& dr, const pipe::Surface& ss, const pipe::Rect& sr, abi::PipeFilter, bool mirror_x,
               bool mirror_y) {
    auto* m = reinterpret_cast<Mach64Dev*>(self);
    uint32_t dst, dp, src, sp;
    const uint32_t cpp = pipe::fmt_info(ds.fmt).bytes;
    if (mirror_x || mirror_y || ds.fmt != ss.fmt || dr.w != sr.w || dr.h != sr.h) return pipe_decline(*self, "blit: scaled, mirrored or converting");
    if ((cpp != 1u && cpp != 2u && cpp != 4u) || !surface(self, ds, dst, dp) || !surface(self, ss, src, sp)) return pipe_decline(*self, "blit: layout");
    if (m->base.hw_lost) return pipe_decline(*self, "blit: engine lost");
    if (dr.w && dr.h) copy(m, dst, dp, dr.x, dr.y, src, sp, sr.x, sr.y, sr.w, sr.h, cpp == 1u ? kPix8 : cpp == 2u ? kPix565 : kPix8888);
    return true;
}

void pipe_caps(FbDev*, abi::PipeCaps& c) {
    c.level = static_cast<uint32_t>(abi::PipeLevel::kFixed), c.features = abi::kPipeFeatHw;
    c.max_tex_size = 1u << kMaxTexLog2, c.max_fs_units = 2, c.max_targets = 1, c.max_attribs = pipe::kMaxAttribs;
    c.max_point_size = c.max_line_width = fm::bits(64.0f);
    auto bit = [](auto e) { return 1u << static_cast<uint32_t>(e); };
    c.env_ops = bit(PipeEnvOp::kReplace) | bit(PipeEnvOp::kModulate) | bit(PipeEnvOp::kInterpolate);
    c.blend_src = 0x43f3, c.blend_dst = 0x3cf; // the factors blend_src() and blend_dst() have
    c.blend_eqs = bit(abi::PipeBlendEq::kAdd), c.stencil_ops = 0;
    c.tex_wraps = bit(abi::PipeWrap::kRepeat) | bit(abi::PipeWrap::kClampToEdge) | bit(abi::PipeWrap::kClamp);
    c.fixed_flags = abi::kPipeFixedColorMask;
    c.target_align = 8; // pitches in units of 8 pixels
}

uint32_t pipe_fmt_caps(FbDev*, PipeFmt f) {
    uint32_t c = pipe::fmt_is_vertex(f) ? abi::kFmtCapVertex : 0u; // the CPU reads vertices
    if (tex_format(f)) c |= abi::kFmtCapFilter | (pipe::fmt_texture_by_caps(f) ? abi::kFmtCapTexture : 0u);
    if (dst_format(f)) c |= abi::kFmtCapRender | abi::kFmtCapBlend;
    return f == PipeFmt::kZ16Unorm ? c | abi::kFmtCapRender : c;
}

} // namespace

bool draw_tris(FbDev* self, const pipe::State& st, const tnl::Batch& b) {
    auto* m = reinterpret_cast<Mach64Dev*>(self);
    if (m->base.hw_lost) return pipe_decline(*self, "draw: engine lost");
    Draw d;
    bool failed;
    if (!prepare(m, st, b, d, failed)) return !failed;
    load(m, d);
    const uint32_t per_tri = (d.vertsize + (d.vertsize > 7u ? 2u : 1u)) * 3u + 1u;
    for (uint32_t i = 0; i + 3u <= b.verts; i += 3u) {
        Packed p[3];
        for (uint32_t k = 0; k < 3u; ++k) pack(d, b, i + k, p[k]);
        const int64_t a = int64_t{p[0].x - p[2].x} * (p[1].y - p[2].y) - int64_t{p[0].y - p[2].y} * (p[1].x - p[2].x);
        if (!a) continue;
        uint32_t* o = emit_begin(m, per_tri);
        o = put_vertex(o, d, p[0], 1, false);
        o = put_vertex(o, d, p[1], 2, false);
        o = put_vertex(o, d, p[2], 3, true);
        *o++ = abi::cpu_to_le32(fm::bits(16.0f / static_cast<float>(a)));
        emit_end(m, o);
    }
    return true;
}

bool pipe_clear(FbDev* self, pipe::State& st, const pipe::Clear& c) {
    auto* m = reinterpret_cast<Mach64Dev*>(self);
    const bool all = c.mask & abi::kPipeClearNoMasks;
    uint32_t off, pitch;
    pipe::Rect r;
    if (m->base.hw_lost) return pipe_decline(*self, "clear: engine lost");
    if (const pipe::Surface& s = st.color[0]; (c.mask & abi::kPipeClearColor) && st.ncolor && s.valid()) {
        const uint32_t pix = dst_format(s.fmt);
        if (!pix || !surface(self, s, off, pitch)) return pipe_decline(*self, "clear: colour buffer", s.width);
        auto field = [&c](uint32_t i, float max) { return static_cast<uint32_t>(fm::iround(fm::clamp(c.color[i], 0.0f, 1.0f) * max)); };
        uint32_t px = pack_constant(c.color);
        if (pix == kPix565) px = field(0, 31.0f) << 11 | field(1, 63.0f) << 5 | field(2, 31.0f);
        else if (pix == kPix1555) px = field(3, 1.0f) << 15 | field(0, 31.0f) << 10 | field(1, 31.0f) << 5 | field(2, 31.0f);
        if (clip_rect(st, s.width, s.height, r)) fill(m, off, pitch, pix, r.x, r.y, r.w, r.h, px, plane_mask(s.fmt, all ? 15u : st.blend[0].color_mask));
    }
    if (const pipe::Surface& s = st.zs; (c.mask & abi::kPipeClearDepth) && s.valid() && (all || st.ds.depth_write)) {
        if (s.fmt != PipeFmt::kZ16Unorm || !surface(self, s, off, pitch)) return pipe_decline(*self, "clear: depth buffer", s.width);
        // plain 16-bit depth (Mesa 7.0 mach64_span.c:121)
        const uint32_t z = static_cast<uint32_t>(fm::iround(fm::clamp(c.depth, 0.0f, 1.0f) * 65535.0f));
        if (clip_rect(st, s.width, s.height, r)) fill(m, off, pitch, kPix565, r.x, r.y, r.w, r.h, z, 0xffffffffu);
    }
    return true;
}

// FbDev::fixed_exact: the notes of the translation, except closest modes of common paths (docs/gpu-3d-interface.md)
bool fixed_exact(FbDev* self, const pipe::State& st) {
    static const char* const kKept[] = {"fog with blending", "fog on a target with alpha", "alpha of a texture without alpha",
                                        "texture alpha with fog", "blend between mipmap levels with two textures",
                                        "nearest minification with two textures", "nearest filter blended between mipmap levels",
                                        "mipmaps of the second texture", "GL_CLAMP with linear filtering", nullptr};
    return fixed_exact_by_notes(*self, [&] {
        Draw d;
        bool failed;
        prepare(reinterpret_cast<Mach64Dev*>(self), st, {}, d, failed);
    }, kKept);
}

// FbDev::cpu_tex_view: levels packed in rows of their width
bool cpu_tex_view(FbDev* self, const pipe::Texture& t, uint32_t level, pipe::TexelView& v) {
    if (!texture_ok(t) || level >= t.levels) return false;
    const uint32_t cpp = pipe::fmt_info(t.fmt).bytes;
    v.off = t.mem.vram + packed_level_offset(t, level), v.width = mip_dim(t.width, level), v.height = mip_dim(t.height, level);
    v.pitch = v.width * cpp, v.fmt = t.fmt;
    return v.off + uint64_t{v.pitch} * v.height <= self->vram_bytes;
}

void init_pipe(FbDev& b) {
    b.pipe_caps = pipe_caps, b.pipe_fmt_caps = pipe_fmt_caps;
    b.pipe_tex_size = pipe_tex_size, b.pipe_tex_write = pipe_tex_write, b.pipe_tex_read = pipe_tex_read;
    b.pipe_clear = pipe_clear, b.pipe_blit = pipe_blit, b.draw_tris = draw_tris;
    b.fixed_exact = fixed_exact, b.cpu_tex_view = cpu_tex_view;
    // VERTEX_n_X_Y holds 16-bit quarter pixels; whether they are signed is unknown, Mesa only ever sent the viewport
    b.tnl_coord_min = 0.0f, b.tnl_coord_max = kCoordMax;
}

} // namespace fb::mach64
