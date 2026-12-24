// ati-rage128: fixed-function triangles of the shared T&L layer, clears, textures and blits (Mesa r128, mesa-remeber DRM)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/ati-rage128/r128_internal.h"

namespace fb::r128 {

namespace {

// The state of a draw in the order it goes out: the context (r128_emit_context), then the textures (r128_emit_tex0/1)
enum Reg : uint32_t {
    kDstPo, kGmc, kScTl, kScBr, kZOff, kZPitch, kZSten, kTexCntl, kMisc, kClrCmpClr, kClrCmpMsk, kFogClr,
    kScale, kSetup, kFpu, kStenRef, kPlane,
    kT0Cntl, kT0Comb, kT0Size, kT0Off, kConst = kT0Off + kTexLevels, kT0Border,
    kT1Cntl, kT1Comb, kT1Off, kT1Border = kT1Off + kTexLevels, kRegs
};
static_assert(kRegs <= kCtxMax);

constexpr uint32_t kCtxRegs = kFogClr + 1u;
constexpr float kCoordMax = 4095.0f;
constexpr uint32_t kWrapToClamp = 0, kWrapToRepeat = 1, kWrapToMirror = 2;

// What a hardware texture unit needs besides its registers: coordinate corrections of the 1/64 texel quirk
struct Unit {
    uint32_t gl = 0;
    uint8_t wrap[2] = {};
    float bias[2] = {};
};

struct Draw {
    uint32_t r[kRegs] = {};
    uint32_t n = 0; // hardware texture units
    Unit unit[2];
    uint32_t fmt = 0, dwords = 3;
    bool spec_rgb = false, spec_dw = false; // the specular colour, the dword of it and the fog factor
};

// A target of the engine: the first pixel at a multiple of 32 bytes, the pitch in pixels
struct Target {
    uint32_t off = 0, pitch = 0;
    bool tiled = false;
};

uint32_t fmt_cpp(PipeFmt f) { return pipe::fmt_info(f).bytes; }

// Tiled depth of the size pipe_zs_size gave
uint32_t zs_pitch(uint32_t width) { return align_to(width, kTilePx); }

bool target(const R128Dev* m, const pipe::Surface& s, Target& t) {
    const uint32_t cpp = fmt_cpp(s.fmt);
    if (!cpp || s.mem.vram > 0xffffffffu) return false;
    uint32_t lines = s.height;
    if (s.driver_zs || s.tiling) {
        if (s.tiling && s.tiling != kTilingR128) return false;
        t.off = static_cast<uint32_t>(s.mem.vram), t.tiled = true;
        t.pitch = s.driver_zs ? zs_pitch(s.width) : s.pitch / cpp;
        lines = align_to(s.height, kTileLines);
        if ((t.off & 4095u) || t.pitch % kTilePx || uint64_t{t.pitch} * lines * cpp > s.mem.size) return false;
    } else if (s.pitch) {
        if (s.pitch % cpp) return false;
        t.off = static_cast<uint32_t>(s.mem.vram), t.pitch = s.pitch / cpp;
    } else {
        pipe::Texture x;
        x.target = s.target, x.fmt = s.fmt, x.width = s.tex_width, x.height = s.tex_height, x.levels = s.levels;
        t.off = static_cast<uint32_t>(s.mem.vram + packed_level_offset(x, s.level)), t.pitch = mip_dim(x.width, s.level);
    }
    return !(t.off & 31u) && t.pitch && !(t.pitch & 7u) && t.pitch <= kMaxPitch && s.width <= t.pitch && s.height <= kMaxTarget &&
           t.off + uint64_t{t.pitch} * lines * cpp <= m->base.vram_bytes;
}

// A colour buffer for draws without one: nothing is written to it
bool scratch(R128Dev* m, uint32_t pitch, uint32_t h, Target& t) {
    const uint64_t bytes = align_to(uint64_t{pitch} * 2u * h, 4096u);
    if (m->scratch_bytes < bytes) {
        if (!m->base.vram_take || !m->base.vram_give) return false;
        if (m->scratch_bytes) hw_wait_idle(&m->base), m->base.vram_give(&m->base, m->scratch_off, m->scratch_bytes), m->scratch_bytes = 0;
        if (!m->base.vram_take(&m->base, bytes, 4096, m->scratch_off)) return false;
        m->scratch_bytes = bytes;
    }
    t.off = static_cast<uint32_t>(m->scratch_off), t.pitch = pitch, t.tiled = false;
    return true;
}

uint32_t target_po(const Target& t) { return pitch_offset(t.off, t.pitch) | (t.tiled ? kPitchTile : 0u); }

// Blend factors for alpha: the colour of a factor is its alpha there
abi::PipeBlendFactor alpha_of(abi::PipeBlendFactor f) {
    using F = abi::PipeBlendFactor;
    switch (f) {
    case F::kSrcColor: return F::kSrcAlpha;
    case F::kOneMinusSrcColor: return F::kOneMinusSrcAlpha;
    case F::kDstColor: return F::kDstAlpha;
    case F::kOneMinusDstColor: return F::kOneMinusDstAlpha;
    case F::kSrcAlphaSaturate: return F::kOne;
    default: return f;
    }
}

uint32_t wrap_mode(const FbDev* dev, abi::PipeWrap w, bool nearest, uint8_t& fix) {
    fix = kWrapToClamp;
    switch (w) {
    case abi::PipeWrap::kRepeat: fix = kWrapToRepeat; return kWrapRepeat;
    case abi::PipeWrap::kMirroredRepeat: fix = kWrapToMirror; return kWrapMirror;
    case abi::PipeWrap::kClampToEdge: return kWrapClamp;
    case abi::PipeWrap::kClamp: return nearest ? kWrapClamp : kWrapBorder; // the border mode clamps like GL_CLAMP
    default: note(dev, "texture wrap mode"); return kWrapClamp;
    }
}

// PRIM_TEX_CNTL_C and friends of a unit (r128SetTexImages): the LOD range picks the levels, the hardware has no clamps
bool texture_regs(const FbDev* dev, const pipe::TexBinding& tb, uint32_t* r, uint32_t& size_pitch, Unit& u, bool& biased, float& bias) {
    const pipe::Texture& t = tb.tex;
    const pipe::Sampler& s = tb.samp;
    const uint32_t top = (t.max_level < t.levels ? t.max_level : t.levels - 1u);
    const uint32_t base = t.base_level < top ? t.base_level : top;
    bool mip = s.mip != abi::PipeMipFilter::kNone, min_lin = s.min == abi::PipeFilter::kLinear, mag_lin = s.mag == abi::PipeFilter::kLinear;
    // a level of detail that never leaves one side of zero takes one filter
    if (s.max_lod <= 0.0f) mip = false, min_lin = mag_lin;
    else if (s.min_lod > 0.0f) mag_lin = min_lin;
    uint32_t first = base, last = base;
    if (mip) {
        first += static_cast<uint32_t>(fm::clamp(s.min_lod, 0.0f, 16.0f));
        if (first > top) first = top;
        last = base + static_cast<uint32_t>(fm::clamp(s.max_lod + 0.5f, 0.0f, 16.0f));
        const uint32_t chain = first + log2_floor(mip_dim(t.width, first) > mip_dim(t.height, first) ? mip_dim(t.width, first) : mip_dim(t.height, first));
        if (last > top) last = top;
        if (last > chain) last = chain;
        if (last < first) last = first;
        if (s.mip == abi::PipeMipFilter::kLinear && (fm::fract(s.min_lod) > 0.0f || (s.max_lod < static_cast<float>(last - base) + 1.0f && fm::fract(s.max_lod) > 0.0f)))
            note(dev, "LOD clamps between levels");
    }
    const uint32_t lw = log2_floor(mip_dim(t.width, first)), lh = log2_floor(mip_dim(t.height, first)), ls = lw > lh ? lw : lh;
    const uint32_t n = last - first + 1u, lmin = ls - (n - 1u);
    if (n == 1u) mip = false;
    for (uint32_t i = 0; i < 4; ++i)
        if (t.swizzle[i] != i) note(dev, "texture swizzle");
    uint32_t min = min_lin ? 1u : 0u;
    if (mip) min = s.mip == abi::PipeMipFilter::kNearest ? (min_lin ? 3u : 2u) : (min_lin ? 5u : 4u);
    const bool nearest = !min_lin && !mag_lin;
    const bool flat = t.target == PipeTexTarget::k1D;
    uint32_t cntl = min << kMinShift | (mag_lin ? kMagLinear : 0u) | (mip ? 0u : kMipDisable) | tex_format(t.fmt) << kTexDtShift;
    cntl |= wrap_mode(dev, s.wrap[0], nearest, u.wrap[0]) << kClampSShift;
    cntl |= (flat ? kWrapRepeat : wrap_mode(dev, s.wrap[1], nearest, u.wrap[1])) << kClampTShift;
    if (flat) u.wrap[1] = kWrapToRepeat;
    r[0] = cntl;
    size_pitch = lw | ls << 4 | lh << 8 | lmin << 12;
    uint32_t addr[kTexLevels];
    for (uint32_t k = 0; k < n && k < kTexLevels; ++k) addr[k] = static_cast<uint32_t>(t.mem.vram + packed_level_offset(t, first + k)) & 0x3fffffffu;
    for (uint32_t j = 0; j < kTexLevels; ++j) r[2 + j] = j < n ? addr[n - 1u - j] : addr[0];
    float border[4];
    pipe::fmt_border(t.fmt, s.border, border);
    r[2 + kTexLevels] = pack_constant(border);
    u.bias[0] = 1.0f / (64.0f * static_cast<float>(1u << lw)), u.bias[1] = 1.0f / (64.0f * static_cast<float>(1u << lh));
    biased = mip || min_lin != mag_lin, bias = s.lod_bias;
    return true;
}

// False: nothing to draw, or with `failed` set nothing the hardware can do
bool prepare(R128Dev* m, const pipe::State& st, const tnl::Batch& b, Draw& d, bool& failed) {
    const FbDev* dev = &m->base;
    const pipe::Surface &zs = st.zs, none{}, &color = st.ncolor ? st.color[0] : none;
    const pipe::Fixed& ff = *st.ff;
    failed = true;
    Target ct, zt;
    uint32_t zcpp = 0;
    if (!color.valid() && !zs.valid()) return pipe_decline(*dev, "draw: no target");
    if (zs.valid()) {
        zcpp = depth_cpp(zs.fmt);
        if (!zcpp || !target(m, zs, zt)) return pipe_decline(*dev, "draw: depth buffer", zs.width);
    }
    if (color.valid()) {
        d.fmt = dst_format(color.fmt);
        if (!d.fmt) return pipe_decline(*dev, "draw: colour format", static_cast<uint32_t>(color.fmt));
        if (!target(m, color, ct)) return pipe_decline(*dev, "draw: colour buffer", color.width);
    } else {
        d.fmt = kDt565;
        if (!scratch(m, align_to(zs.width, 8u), zs.height, ct)) return pipe_decline(*dev, "draw: no colour buffer for a depth-only draw");
    }
    uint32_t w = color.valid() ? color.width : zs.width, h = color.valid() ? color.height : zs.height;
    if (color.valid() && zs.valid()) w = w < zs.width ? w : zs.width, h = h < zs.height ? h : zs.height;
    pipe::Rect clip;
    failed = false;
    if (!clip_rect(st, w, h, clip)) return false;
    if (b.fill && (st.rs.flags & abi::kPipeRsPolyStipple)) note(dev, "polygon stipple");

    uint32_t* r = d.r;
    const pipe::Blend& bl = st.blend[0];
    const bool fog = ff.fog != abi::PipeFog::kOff, has_alpha = color.valid() && fmt_alpha(color.fmt), blend = color.valid() && bl.enable;
    r[kDstPo] = target_po(ct);
    r[kGmc] = kGmcDstPitchOffset | kGmcDstClipping | kGmcBrushSolid | d.fmt << kGmcDstShift | kGmcSrcColor | kRop3S << kGmcRop3Shift |
              kGmcSrcMemory | kGmc3dFcn | kGmcClrCmpDis | kGmcAuxClipDis | kGmcWrMskDis;
    r[kScTl] = clip.y << 16 | clip.x, r[kScBr] = (clip.y + clip.h - 1u) << 16 | (clip.x + clip.w - 1u);
    if (color.valid() && bl.logic && bl.logic_op != abi::PipeLogicOp::kCopy) note(dev, "logic op");

    // depth and stencil; the stencil lives in the top byte of the 24-bit depth buffer
    uint32_t tex_cntl = 0, zsten = (zcpp == 4u ? kZPix24 : kZPix16) | 7u << kZTestShift | 7u << kStencilTestShift;
    const bool stencil = st.ds.stencil && zcpp == 4u;
    if (zs.valid()) {
        r[kZOff] = zt.off, r[kZPitch] = zt.pitch / 8u | (zt.tiled ? kZTile : 0u);
        if (st.ds.depth_test || stencil) {
            tex_cntl |= kZEnable;
            if (st.ds.depth_test) zsten = (zsten & ~(7u << kZTestShift)) | compare(st.ds.depth_func) << kZTestShift;
            if (st.ds.depth_test && st.ds.depth_write) tex_cntl |= kZWrite;
        }
        if (stencil) {
            const pipe::Stencil& f = st.ds.front;
            const pipe::Stencil& k = st.ds.back;
            if (k.func != f.func || k.fail != f.fail || k.zfail != f.zfail || k.zpass != f.zpass || k.ref != f.ref || k.mask != f.mask ||
                k.writemask != f.writemask)
                note(dev, "two-sided stencil");
            tex_cntl |= kStencilEnable;
            zsten = (zsten & ~(7u << kStencilTestShift)) | compare(f.func) << kStencilTestShift;
            zsten |= static_cast<uint32_t>(f.fail) << kSFailShift | static_cast<uint32_t>(f.zfail) << kZFailShift |
                     static_cast<uint32_t>(f.zpass) << kZPassShift;
            r[kStenRef] = uint32_t{f.ref} | uint32_t{f.mask} << 16 | uint32_t{f.writemask} << 24;
        }
    } else {
        r[kZOff] = ct.off, r[kZPitch] = ct.pitch / 8u;
    }
    r[kZSten] = zsten;

    // blending, alpha test and fog
    uint32_t misc = kMiscScale3dTexmapShade | kMiscPixReplicate, scale = kScaleDitherTable | kDitherInitReset | kScale3dTexmapShade |
                    kScalePixReplicate | 1u << kBlendSrcShift | 7u << kAlphaTestShift | kTexMapAlphaInTexture | kTexCacheLine4qw;
    if (blend) {
        using F = abi::PipeBlendFactor;
        F sf = bl.src_rgb, df = bl.dst_rgb;
        if (!has_alpha) { // a destination alpha of one
            if (sf == F::kDstAlpha) sf = F::kOne;
            else if (sf == F::kOneMinusDstAlpha || sf == F::kSrcAlphaSaturate) sf = F::kZero;
            if (df == F::kDstAlpha) df = F::kOne;
            else if (df == F::kOneMinusDstAlpha) df = F::kZero;
        }
        uint32_t s = blend_factor(sf, true), t = blend_factor(df, false);
        if (s == 0xffu || t == 0xffu) note(dev, "blend factor"), s = s == 0xffu ? 1u : s, t = t == 0xffu ? 0u : t;
        if (bl.eq_rgb != abi::PipeBlendEq::kAdd && bl.eq_rgb != abi::PipeBlendEq::kSubtract) note(dev, "blend equation");
        if (has_alpha && (bl.color_mask & 8u) &&
            (alpha_of(bl.src_a) != alpha_of(bl.src_rgb) || alpha_of(bl.dst_a) != alpha_of(bl.dst_rgb) || bl.eq_a != bl.eq_rgb))
            note(dev, "separate alpha blending");
        misc |= s << kBlendSrcShift | t << kBlendDstShift | (bl.eq_rgb == abi::PipeBlendEq::kSubtract ? kCombSubClamp : kCombAddClamp);
        tex_cntl |= kAlphaEnable;
    } else {
        misc |= 1u << kBlendSrcShift;
    }
    if (ff.alpha_func != abi::PipeCompare::kAlways) {
        misc |= compare(ff.alpha_func) << kAlphaTestShift | unorm8(ff.alpha_ref);
        tex_cntl |= kAlphaTestEnable;
    } else {
        misc |= 7u << kAlphaTestShift;
    }
    if (fog) tex_cntl |= kFogEnable;
    r[kFogClr] = pack_constant(ff.fog_color) & 0xffffffu;
    r[kClrCmpMsk] = 0xffffffffu;
    r[kPlane] = color.valid() ? plane_mask(color.fmt, bl.color_mask) : 0u;
    if (!stencil) r[kStenRef] = 0xffff0000u;

    // textures: GL units in order on the hardware units, a lone second one on the first (r128UpdateTextureState)
    const uint32_t units = tnl::tex_units(st);
    for (uint32_t u = 0; u < abi::kPipeFixedUnits; ++u) {
        if (!(units >> u & 1u)) continue;
        const pipe::Texture& t = st.tex[1][u].tex;
        if (!texture_ok(t) || (t.mem.vram & 31u) || t.mem.vram + packed_level_offset(t, t.levels) > dev->vram_bytes) {
            note(dev, "texture of this size or format");
            continue;
        }
        if (d.n == 2) {
            note(dev, "a third texture unit");
            break;
        }
        d.unit[d.n++].gl = u;
    }
    bool biased = false, consts[2] = {}, alpha_one = false;
    float bias = 0.0f;
    uint32_t sec_size = 0;
    for (uint32_t k = 0; k < d.n; ++k) {
        const uint32_t u = d.unit[k].gl;
        const pipe::TexBinding& tb = st.tex[1][u];
        uint32_t* tr = r + (k ? kT1Cntl : kT0Cntl), size_pitch = 0, comb = 0;
        bool b_k = false;
        float bias_k = 0.0f;
        if (k) { // the second packet has no size: it rides in the first one's
            uint32_t tmp[3 + kTexLevels];
            texture_regs(dev, tb, tmp, size_pitch, d.unit[k], b_k, bias_k);
            tr[0] = tmp[0] | kSecSelectSecST;
            for (uint32_t j = 0; j < kTexLevels + 1u; ++j) tr[2 + j] = tmp[2 + j];
            sec_size = size_pitch;
        } else {
            uint32_t tmp[3 + kTexLevels];
            texture_regs(dev, tb, tmp, size_pitch, d.unit[k], b_k, bias_k);
            tr[0] = tmp[0], tr[2] = size_pitch;
            for (uint32_t j = 0; j < kTexLevels; ++j) tr[3 + j] = tmp[2 + j];
            r[kT0Border] = tmp[2 + kTexLevels];
        }
        if (b_k) {
            if (biased && bias_k != bias) note(dev, "LOD bias of two units");
            biased = true, bias = bias_k;
        }
        bool one = false;
        if (!combine_unit(ff.unit[u].env, u, k, fmt_alpha(tb.tex.fmt), m->chip == Chip::kPlain, comb, consts[k], one)) {
            note(dev, "texture environment");
            comb = kCombModulate | kCfTex | (k ? kIfPrevColor : kIfIntColor) | kCombModulate << kCombAShift | kAfTexAlpha | (k ? kIaPrevAlpha : kIaIntAlpha);
        }
        tr[1] = comb, alpha_one |= one;
        tex_cntl |= k ? kSecTexmapEnable : kTexmapEnable;
    }
    if (d.n == 2) {
        r[kT0Size] |= sec_size << 16, scale |= kTexCacheSplit;
        if (consts[0] && consts[1] &&
            pack_constant(ff.unit[d.unit[0].gl].env.constant) != pack_constant(ff.unit[d.unit[1].gl].env.constant))
            note(dev, "two texture environment colours");
    }
    r[kConst] = consts[0] || !consts[1] ? (d.n ? pack_constant(ff.unit[d.unit[0].gl].env.constant) : 0u) : pack_constant(ff.unit[d.unit[1].gl].env.constant);
    if (alpha_one) {
        if ((consts[0] || consts[1]) && r[kConst] >> 24 != 0xffu) note(dev, "texture environment");
        r[kConst] |= 0xff000000u;
    }
    long field = 0x3f - static_cast<long>(fm::round_even(fm::clamp(bias, -16.0f, 16.0f) * 128.0f));
    if (field < -128 || field > 127) note(dev, "LOD bias"), field = field < -128 ? -128 : 127;
    tex_cntl |= (static_cast<uint32_t>(field) & 0xffu) << kLodBiasShift;
    const bool spec = pipe::color_sum(ff);
    if (spec) tex_cntl |= kSpecEnable;
    d.spec_rgb = spec, d.spec_dw = spec || fog;
    d.dwords = 3u + (d.n ? 1u : 0u) + 1u + (d.spec_dw ? 1u : 0u) + 2u * d.n;
    // blending and the alpha test take MISC_3D_STATE_CNTL_REG, SCALE_3D_CNTL keeps Mesa's defaults (r128UpdateAlphaMode)
    r[kTexCntl] = tex_cntl, r[kMisc] = misc, r[kScale] = scale;
    r[kSetup] = kSetupCntl, r[kFpu] = kVcFpuSetup;
    return true;
}

// Sends the state the card does not have; a new target ends the batch, the texture cache is flushed after other work.
// What the engine wrote leaves the pixel cache only at the end of a batch: textured draws after 2D work start a new one
void load(R128Dev* m, const Draw& d) {
    const uint32_t* r = d.r;
    if (m->ctx_valid && !__builtin_memcmp(m->ctx, r, sizeof(d.r))) return;
    if (m->ctx_valid && (m->ctx[kDstPo] != r[kDstPo] || m->ctx[kZOff] != r[kZOff])) kick(m), m->ctx_valid = false;
    if (!m->ctx_valid && d.n && m->tail) kick(m);
    const bool flush = !m->ctx_valid;
    uint32_t* p = emit_regs(m, kRegDstPitchOffsetC, kCtxRegs);
    for (uint32_t i = 0; i < kCtxRegs; ++i) p[i] = r[i];
    if (flush) p[kTexCntl] |= kTexCacheFlush;
    emit(m, kRegScale3dCntl, r[kScale]);
    p = emit_begin(m, 3);
    p[0] = pkt1(kRegSetupCntl, kRegVcFpuSetup), p[1] = r[kSetup], p[2] = r[kFpu];
    emit_end(m, p + 3);
    emit(m, kRegDpWriteMask, 0xffffffffu);
    p = emit_regs(m, kRegStenRefMaskC, 2);
    p[0] = r[kStenRef], p[1] = r[kPlane];
    emit(m, kRegWindowXYOffset, 0);
    emit(m, kRegAuxScCntl, 0);
    if (d.n) {
        p = emit_regs(m, kRegPrimTexCntlC, 3u + kTexLevels);
        for (uint32_t i = 0; i < 3u + kTexLevels; ++i) p[i] = r[kT0Cntl + i];
        p = emit_regs(m, kRegConstantColorC, 2);
        p[0] = r[kConst], p[1] = r[kT0Border];
    }
    if (d.n == 2) {
        p = emit_regs(m, kRegSecTexCntlC, 2u + kTexLevels);
        for (uint32_t i = 0; i < 2u + kTexLevels; ++i) p[i] = r[kT1Cntl + i];
        emit(m, kRegSecTexBorderC, r[kT1Border]);
    }
    __builtin_memcpy(m->ctx, r, sizeof(d.r));
    m->ctx_valid = true;
}

// s and t of a vertex and unit, divided by q
void coords(const tnl::Batch& b, uint32_t i, uint32_t gl, float& s, float& t, float& q) {
    const float* c = b.tex(i, gl);
    q = c[3] != 0.0f ? c[3] : 1.0f;
    s = c[0] / q, t = c[1] / q;
}

// Per batch: repeating coordinates moved below zero by whole (mirrored: even) periods, clamped ones by the quirk's
// 1/64 texel of the base level (r128SetupTexShift)
void tex_shift(const Draw& d, const tnl::Batch& b, float (&add)[2][2]) {
    for (uint32_t k = 0; k < d.n; ++k)
        for (uint32_t j = 0; j < 2; ++j) {
            if (d.unit[k].wrap[j] == kWrapToClamp) {
                add[k][j] = d.unit[k].bias[j];
                continue;
            }
            float hi = 0.0f;
            for (uint32_t i = 0; i < b.verts; ++i) {
                float st[2], q;
                coords(b, i, d.unit[k].gl, st[0], st[1], q);
                if (!i || st[j] > hi) hi = st[j];
            }
            float shift = -(fm::floor(hi) + 1.0f);
            if (d.unit[k].wrap[j] == kWrapToMirror && fm::fract(shift * 0.5f) != 0.0f) shift -= 1.0f;
            add[k][j] = shift;
        }
}

uint64_t pipe_tex_size(FbDev*, const pipe::Texture& t) {
    const bool flat = t.target == PipeTexTarget::k2D || t.target == PipeTexTarget::k1D;
    if (!flat || t.depth != 1 || t.samples > 1 || t.width > kMaxPitch || t.height > kMaxTarget || (!tex_format(t.fmt) && !depth_cpp(t.fmt))) return 0;
    if (texture_ok(t)) return packed_level_offset(t, t.levels);
    return t.levels == 1 ? packed_level_offset(t, 1) : 0; // other sizes are render targets only
}

// Tiled depth: whole tile rows of 64 pixel wide rows
uint64_t pipe_zs_size(FbDev* self, PipeFmt f, uint32_t width, uint32_t height, uint32_t) {
    const auto* m = reinterpret_cast<const R128Dev*>(self);
    const uint32_t cpp = depth_cpp(f);
    if (!m->tile_depth || !cpp || !width || !height || width > kMaxTarget || height > kMaxTarget) return 0;
    return align_to(uint64_t{zs_pitch(width)} * cpp * align_to(height, kTileLines), 4096u);
}

bool tex_rows(R128Dev* m, const pipe::Texture& t, uint32_t level, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint8_t* data, bool write) {
    const uint32_t cpp = fmt_cpp(t.fmt), row = w * cpp;
    if (!h || !w) return true;
    if (t.driver_zs) {
        if (level || t.mem.vram > 0xffffffffu) return false;
        const Surf2d s{static_cast<uint32_t>(t.mem.vram), zs_pitch(t.width) * cpp, true};
        return staged_rows(m, s, cpp, x, y, w, h, data, row, write);
    }
    const uint32_t pitch = mip_dim(t.width, level) * cpp;
    const uint64_t at = t.mem.vram + packed_level_offset(t, level);
    if (at + uint64_t{y + h - 1u} * pitch + x * cpp + row > m->base.vram_bytes) return false;
    hw_wait_idle(&m->base);
    for (uint32_t j = 0; j < h; ++j, data += row) vram_bytes(m, static_cast<uint32_t>(at + uint64_t{y + j} * pitch + x * cpp), data, row, write);
    return true;
}

bool pipe_tex_write(FbDev* self, const pipe::Texture& t, uint32_t level, uint32_t, uint32_t x, uint32_t y, uint32_t w, uint32_t h, const void* data) {
    auto* m = reinterpret_cast<R128Dev*>(self);
    const bool ok = tex_rows(m, t, level, x, y, w, h, const_cast<uint8_t*>(static_cast<const uint8_t*>(data)), true);
    m->ctx_valid = false; // the next draw flushes the texture cache
    return ok;
}

bool pipe_tex_read(FbDev* self, const pipe::Texture& t, uint32_t level, uint32_t, uint32_t x, uint32_t y, uint32_t w, uint32_t h, void* data) {
    return tex_rows(reinterpret_cast<R128Dev*>(self), t, level, x, y, w, h, static_cast<uint8_t*>(data), false);
}

// Copies of one format and size; gpu-srv does the others on the CPU
bool pipe_blit(FbDev* self, const pipe::Surface& ds, const pipe::Rect& dr, const pipe::Surface& ss, const pipe::Rect& sr, abi::PipeFilter, bool mirror_x,
               bool mirror_y) {
    auto* m = reinterpret_cast<R128Dev*>(self);
    Target d, s;
    const uint32_t cpp = fmt_cpp(ds.fmt), dt = dt_of_bytes(cpp);
    if (mirror_x || mirror_y || ds.fmt != ss.fmt || dr.w != sr.w || dr.h != sr.h) return pipe_decline(*self, "blit: scaled, mirrored or converting");
    if (ds.driver_zs || ss.driver_zs) return pipe_decline(*self, "blit: depth in tiles");
    if (!dt || cpp == 3u || !target(m, ds, d) || !target(m, ss, s)) return pipe_decline(*self, "blit: layout");
    if ((d.tiled || s.tiled) && d.off == s.off) return pipe_decline(*self, "blit: within a tiled buffer");
    if (m->base.hw_lost) return pipe_decline(*self, "blit: engine lost");
    if (!dr.w || !dr.h) return true;
    Surf2d a{d.off, d.pitch * cpp, d.tiled}, b{s.off, s.pitch * cpp, s.tiled};
    uint32_t dx = dr.x, dy = dr.y, sx = sr.x, sy = sr.y;
    if (!surf_place(m, a, cpp, dx, dy, dr.w, dr.h) || !surf_place(m, b, cpp, sx, sy, sr.w, sr.h)) return pipe_decline(*self, "blit: layout");
    copy(m, a, dx, dy, b, sx, sy, sr.w, sr.h, dt);
    return true;
}

void pipe_caps(FbDev*, abi::PipeCaps& c) {
    c.level = static_cast<uint32_t>(abi::PipeLevel::kFixed), c.features = abi::kPipeFeatHw;
    c.max_tex_size = 1u << kMaxTexLog2, c.max_fs_units = 2, c.max_targets = 1, c.max_attribs = pipe::kMaxAttribs;
    c.max_point_size = c.max_line_width = fm::bits(64.0f);
    auto bit = [](auto e) { return 1u << static_cast<uint32_t>(e); };
    c.env_ops = bit(PipeEnvOp::kReplace) | bit(PipeEnvOp::kModulate) | bit(PipeEnvOp::kAdd) | bit(PipeEnvOp::kAddSigned) | bit(PipeEnvOp::kInterpolate);
    c.blend_src = c.blend_dst = 0;
    for (uint32_t f = 0; f < 15u; ++f) {
        if (blend_factor(static_cast<abi::PipeBlendFactor>(f), true) != 0xffu) c.blend_src |= 1u << f;
        if (blend_factor(static_cast<abi::PipeBlendFactor>(f), false) != 0xffu) c.blend_dst |= 1u << f;
    }
    c.blend_eqs = bit(abi::PipeBlendEq::kAdd) | bit(abi::PipeBlendEq::kSubtract), c.stencil_ops = 0xff;
    c.tex_wraps = bit(abi::PipeWrap::kRepeat) | bit(abi::PipeWrap::kMirroredRepeat) | bit(abi::PipeWrap::kClampToEdge) | bit(abi::PipeWrap::kClamp);
    c.fixed_flags = abi::kPipeFixedColorMask;
    c.target_align = 8; // pitches in units of 8 pixels
}

uint32_t pipe_fmt_caps(FbDev*, PipeFmt f) {
    uint32_t c = pipe::fmt_is_vertex(f) ? abi::kFmtCapVertex : 0u; // the CPU reads vertices
    if (tex_format(f)) c |= abi::kFmtCapFilter | (pipe::fmt_texture_by_caps(f) ? abi::kFmtCapTexture : 0u);
    if (dst_format(f)) c |= abi::kFmtCapRender | abi::kFmtCapBlend;
    return depth_cpp(f) ? c | abi::kFmtCapRender : c;
}

} // namespace

bool draw_tris(FbDev* self, const pipe::State& st, const tnl::Batch& b) {
    auto* m = reinterpret_cast<R128Dev*>(self);
    if (m->base.hw_lost || !m->cce) return pipe_decline(*self, "draw: engine lost");
    Draw d;
    bool failed;
    if (!prepare(m, st, b, d, failed)) return !failed;
    if (b.verts < 3u) return true;
    load(m, d);
    float add[2][2] = {};
    tex_shift(d, b, add);
    // projective coordinates: q folds into the one W of both units
    bool proj_differs = false;
    const uint32_t fmt = (d.n ? kVfRhw | kVfST : 0u) | kVfDiffuse | (d.spec_dw ? kVfSpec : 0u) | (d.n == 2 ? kVfST2 : 0u);
    const uint32_t per_chunk = kVtxChunk / (d.dwords * 4u) / 3u * 3u;
    for (uint32_t at = 0; at < b.verts;) {
        uint32_t n = b.verts - at < per_chunk ? b.verts - at : per_chunk;
        n -= n % 3u;
        if (!n) break;
        uint32_t gart;
        uint32_t* v;
        if (!vtx_alloc(m, n * d.dwords * 4u, gart, v)) return pipe_decline(*self, "draw: vertex memory");
        for (uint32_t i = at; i < at + n; ++i) {
            const tnl::Vertex& x = b.vertex(i);
            float s[2], t[2], q[2] = {1.0f, 1.0f};
            for (uint32_t k = 0; k < d.n; ++k) coords(b, i, d.unit[k].gl, s[k], t[k], q[k]);
            if (d.n == 2 && q[0] != q[1]) proj_differs = true;
            *v++ = abi::cpu_to_le32(fm::bits(x.x)), *v++ = abi::cpu_to_le32(fm::bits(x.y));
            *v++ = abi::cpu_to_le32(fm::bits(fm::clamp(x.z, 0.0f, 1.0f)));
            if (d.n) *v++ = abi::cpu_to_le32(fm::bits(x.rhw * q[0]));
            *v++ = abi::cpu_to_le32(x.argb);
            if (d.spec_dw) *v++ = abi::cpu_to_le32((d.spec_rgb ? x.spec & 0xffffffu : 0u) | (x.spec & 0xff000000u));
            for (uint32_t k = 0; k < d.n; ++k)
                *v++ = abi::cpu_to_le32(fm::bits(s[k] + add[k][0])), *v++ = abi::cpu_to_le32(fm::bits(t[k] + add[k][1]));
        }
        uint32_t* p = emit_begin(m, 5);
        p[0] = pkt3(kOpRndrGenIndxPrim, 4), p[1] = gart, p[2] = n, p[3] = fmt, p[4] = kPrimTriList | kWalkList | n << 16;
        emit_end(m, p + 5);
        at += n;
    }
    if (proj_differs) note(self, "projective textures of two units with different q");
    return true;
}

bool pipe_clear(FbDev* self, pipe::State& st, const pipe::Clear& c) {
    auto* m = reinterpret_cast<R128Dev*>(self);
    const bool all = c.mask & abi::kPipeClearNoMasks;
    pipe::Rect r;
    Target t;
    if (m->base.hw_lost) return pipe_decline(*self, "clear: engine lost");
    if (const pipe::Surface& s = st.color[0]; (c.mask & abi::kPipeClearColor) && st.ncolor && s.valid()) {
        const uint32_t dt = dst_format(s.fmt);
        if (!dt || !target(m, s, t)) return pipe_decline(*self, "clear: colour buffer", s.width);
        auto field = [&c](uint32_t i, float max) { return static_cast<uint32_t>(fm::iround(fm::clamp(c.color[i], 0.0f, 1.0f) * max)); };
        uint32_t px = pack_constant(c.color);
        if (dt == kDt565) px = field(0, 31.0f) << 11 | field(1, 63.0f) << 5 | field(2, 31.0f);
        else if (dt == kDt1555) px = field(3, 1.0f) << 15 | field(0, 31.0f) << 10 | field(1, 31.0f) << 5 | field(2, 31.0f);
        const uint32_t cpp = fmt_cpp(s.fmt);
        Surf2d d{t.off, t.pitch * cpp, t.tiled};
        uint32_t x, y;
        if (clip_rect(st, s.width, s.height, r) && (x = r.x, y = r.y, surf_place(m, d, cpp, x, y, r.w, r.h)))
            fill(m, d, dt, x, y, r.w, r.h, px, plane_mask(s.fmt, all ? 15u : st.blend[0].color_mask));
    }
    if (const pipe::Surface& s = st.zs; (c.mask & (abi::kPipeClearDepth | abi::kPipeClearStencil)) && s.valid()) {
        const uint32_t cpp = depth_cpp(s.fmt);
        if (!cpp || !target(m, s, t)) return pipe_decline(*self, "clear: depth buffer", s.width);
        uint32_t value, mask = 0;
        if (cpp == 2u) {
            value = static_cast<uint32_t>(fm::iround(fm::clamp(c.depth, 0.0f, 1.0f) * 65535.0f));
            if ((c.mask & abi::kPipeClearDepth) && (all || st.ds.depth_write)) mask = 0xffffffffu;
        } else {
            // Z 23:0, S 31:24 (Mesa 7.0 r128_span.c:223, :323)
            value = static_cast<uint32_t>(fm::clamp(c.depth, 0.0f, 1.0f) * 16777215.0f + 0.5f) | uint32_t{c.stencil} << 24;
            if ((c.mask & abi::kPipeClearDepth) && (all || st.ds.depth_write)) mask |= 0xffffffu;
            if (c.mask & abi::kPipeClearStencil) mask |= (all ? 0xffu : uint32_t{st.ds.front.writemask}) << 24;
        }
        Surf2d d{t.off, t.pitch * cpp, t.tiled};
        uint32_t x, y;
        if (mask && clip_rect(st, s.width, s.height, r) && (x = r.x, y = r.y, surf_place(m, d, cpp, x, y, r.w, r.h)))
            fill(m, d, cpp == 2u ? kDt565 : kDt8888, x, y, r.w, r.h, value, mask);
    }
    return true;
}

void init_pipe(FbDev& b) {
    b.pipe_caps = pipe_caps, b.pipe_fmt_caps = pipe_fmt_caps;
    b.pipe_tex_size = pipe_tex_size, b.pipe_tex_write = pipe_tex_write, b.pipe_tex_read = pipe_tex_read, b.pipe_zs_size = pipe_zs_size;
    b.pipe_clear = pipe_clear, b.pipe_blit = pipe_blit, b.draw_tris = draw_tris;
    // Mesa only ever sent window coordinates: whether the setup takes others is unknown
    b.tnl_coord_min = 0.0f, b.tnl_coord_max = kCoordMax;
}

} // namespace fb::r128
