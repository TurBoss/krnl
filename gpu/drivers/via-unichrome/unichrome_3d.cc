// via-unichrome: fixed-function triangles of the shared T&L layer, clears, textures and blits (Mesa unichrome, mesa-remeber DRM)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/via-unichrome/state.h"
#include "drivers/via-unichrome/unichrome_internal.h"

namespace fb::unichrome {

namespace {

// NotTex attributes of a draw in the order they go out: surface and clip (DRM via_pkt_surface), then the state of Mesa
// viaEmitState
enum Nt : uint32_t {
    kNtDbL, kNtDbH, kNtDbFm, kNtZL, kNtZH, kNtZType, kNtClipTB, kNtClipLR, kNtEnable, kNtMask, kNtRop, kNtZMode, kNtStRef, kNtStMode,
    kNtAt, kNtBlCsat, kNtBlCop, kNtBlAsat, kNtBlAop, kNtBlRCa, kNtBlRFCa, kNtBlRCbias, kNtBlRCb, kNtBlRFCb, kNtBlRAa, kNtBlRAb,
    kNtFogLF, kNtFogCL, kNtFogCH, kNtLP, kNtLPRF, kNtPixGC, kNtRegs
};
constexpr uint8_t kNtSub[kNtRegs] = {kHDBBasL, kHDBBasH, kHDBFM, kHZWBBasL, kHZWBBasH, kHZWBType, kHClipTB, kHClipLR, kHEnable, kHFBBMSKL,
                                     kHROP, kHZWTMD, kHSTREF, kHSTMD, kHATMD, kHABLCsat, kHABLCop, kHABLAsat, kHABLAop, kHABLRCa,
                                     kHABLRFCa, kHABLRCbias, kHABLRCb, kHABLRFCb, kHABLRAa, kHABLRAb, kHFogLF, kHFogCL, kHFogCH, kHLP,
                                     kHLPRF, kHPixGC};
// Filters and environment of a unit (Mesa viaEmitState)
enum Tc : uint32_t { kTcTb, kTcMpmd, kTcCsat, kTcCop, kTcMpFog, kTcAsat, kTcRCb, kTcRAa, kTcRFog, kTcRCa, kTcRCc, kTcRCbias, kTcTbc, kTcTrah, kTcRegs };
constexpr uint8_t kTcSub[kTcRegs] = {kTxTB, kTxMPMD, kTxTBLCsat, kTxTBLCop, kTxTBLMPfog, kTxTBLAsat, kTxTBLRCb, kTxTBLRAa, kTxTBLRFog, kTxTBLRCa,
                                     kTxTBLRCc, kTxTBLRCbias, kTxTBC, kTxTRAH};

// The image of a unit (DRM via_emit_texture)
struct Image {
    uint32_t fm = 0, levels = 0, we[2] = {}, he[2] = {}, bash[4] = {}, basl[kTexLevels] = {}, pit[kTexLevels] = {};
};

struct Regs {
    uint32_t nt[kNtRegs] = {};
    Image img[kTexStages];
    uint32_t tc[kTexStages][kTcRegs] = {};
    uint32_t stages = 0, smd = 0;
};
static_assert(sizeof(Regs) <= kCtxWords * 4u);

struct Draw {
    Regs r;
    uint32_t cmdb = kCmdB | kVmX | kVmY | kVmZ | kVmCd, words = 4; // dwords per vertex
    uint32_t unit[kTexStages] = {};
    uint64_t tex_lo[kTexStages] = {}, tex_hi[kTexStages] = {};
    bool w = false, cs = false, spec = false;
    uint64_t lo = ~uint64_t{0}, hi = 0; // memory the draw writes
};

constexpr float kCoordMax = static_cast<float>(kMaxSurface);

PipeFmt depth_color(PipeFmt z) { return z == PipeFmt::kZ16Unorm ? PipeFmt::kB5G6R5Unorm : PipeFmt::kB8G8R8A8Unorm; }
// Z24S8 in the layout of the engine: the depth above the stencil byte (Mesa 7.0 via_span.c:119, via_ioctl.c:239)
bool hw_zs(const pipe::Surface& s) { return s.fmt == PipeFmt::kZ24UnormS8Uint && (s.driver_zs || !s.pitch); }
bool hw_zs(const pipe::Texture& t) { return t.fmt == PipeFmt::kZ24UnormS8Uint && (t.driver_zs || t.driver_layout); }
uint32_t z24_to_hw(uint32_t v) { return v << 8 | v >> 24; }
uint32_t z24_from_hw(uint32_t v) { return v >> 8 | v << 24; }

pipe::Texture texture_of(const pipe::Surface& s) {
    pipe::Texture t;
    t.target = s.target, t.fmt = s.fmt, t.width = s.tex_width, t.height = s.tex_height, t.levels = s.levels, t.mem = s.mem, t.driver_layout = true;
    return t;
}

// Address and pitch of a target (DRM via_check_surface); false: not one the engine draws to
bool surface(const FbDev* dev, const pipe::Surface& s, uint32_t& off, uint32_t& pitch) {
    const uint32_t cpp = pipe::fmt_info(s.fmt).bytes;
    if (!cpp || s.samples > 1 || s.tiling || s.layer) return false;
    uint64_t at = s.mem.vram;
    if (s.pitch) {
        pitch = s.pitch;
    } else {
        const pipe::Texture t = texture_of(s);
        if (!flat_target(t.target) || s.level >= t.levels) return false;
        at += level_offset(t, s.level), pitch = level_pitch(t, s.level);
    }
    if (s.fmt == PipeFmt::kZ24UnormS8Uint && !hw_zs(s)) return false;
    off = static_cast<uint32_t>(at);
    return !(at % 64u) && !(pitch % 16u) && pitch <= kDbPitchMask && s.width && s.height && s.width <= kMaxSurface && s.height <= kMaxSurface &&
           pitch >= s.width * cpp && at + uint64_t{pitch} * (s.height - 1u) + uint64_t{s.width} * cpp <= dev->vram_bytes;
}

uint32_t wrap_of(const FbDev* dev, abi::PipeWrap w, bool linear) {
    using W = abi::PipeWrap;
    switch (w) {
    case W::kRepeat: return kWrapRepeat;
    case W::kMirroredRepeat: return kWrapMirror;
    case W::kClampToEdge: return kWrapClamp;
    case W::kClamp:
        if (linear) note(dev, "GL_CLAMP with linear filtering"); // the edge without the border colour
        return kWrapClamp;
    default: note(dev, "texture wrap mode"); return kWrapClamp;
    }
}

// The levels of a texture from its base level on, at most ten, and its filters (Mesa viaSetTexImages, get_minmag_filter)
void texture_regs(const FbDev* dev, const pipe::TexBinding& tb, Image& im, uint32_t* tc) {
    const pipe::Texture& t = tb.tex;
    const pipe::Sampler& s = tb.samp;
    const uint32_t base = t.base_level < t.levels ? t.base_level : t.levels - 1u;
    const uint32_t last = t.max_level < t.levels - 1u ? t.max_level : t.levels - 1u;
    const uint32_t have = last >= base ? last - base + 1u : 1u;
    bool min_lin = s.min == abi::PipeFilter::kLinear, mag_lin = s.mag == abi::PipeFilter::kLinear;
    bool mip = s.mip != abi::PipeMipFilter::kNone && have > 1u;
    // a largest level of detail of 0 magnifies only, a smallest above 0 minifies only
    if (s.max_lod <= 0.0f) mip = false, min_lin = mag_lin;
    else if (s.min_lod > 0.0f && !mip) mag_lin = min_lin;
    else if (mip && (s.min_lod > 0.0f || s.max_lod < static_cast<float>(have - 1u))) note(dev, "LOD clamps");
    if (s.lod_bias != 0.0f) note(dev, "LOD bias"); // Mesa's constant level of detail is no bias
    for (uint32_t i = 0; i < 4; ++i)
        if (t.swizzle[i] != i) note(dev, "texture swizzle");
    uint32_t n = mip ? have : 1u;
    if (n > kTexLevels) {
        if (s.max_lod > static_cast<float>(kTexLevels - 1u)) note(dev, "mipmap levels past the tenth");
        n = kTexLevels;
    }
    im = {};
    im.fm = tex_format(t.fmt), im.levels = n;
    for (uint32_t i = 0; i < n; ++i) {
        const uint32_t l = base + i, addr = static_cast<uint32_t>(t.mem.vram + level_offset(t, l));
        im.we[i / 6u] |= log2_floor(level_dim(t.width, l)) << (i % 6u * 4u);
        im.he[i / 6u] |= log2_floor(level_dim(t.height, l)) << (i % 6u * 4u);
        im.bash[i / 3u] |= (addr >> 24) << (i % 3u * 8u);
        im.basl[i] = addr & 0xffffffu, im.pit[i] = log2_floor(level_pitch(t, l)) << kPitchExpShift;
    }
    uint32_t tb_reg = (min_lin ? kTbMinLinear : 0u) | (mag_lin ? kTbMagLinear : 0u);
    if (mip) tb_reg |= s.mip == abi::PipeMipFilter::kLinear ? kTbMipLinear : kTbMipNearest;
    tc[kTcTb] = tb_reg;
    tc[kTcMpmd] = wrap_of(dev, s.wrap[0], min_lin || mag_lin) << kWrapSShift | wrap_of(dev, s.wrap[1], min_lin || mag_lin) << kWrapTShift;
}

// Units without a texture read 32 bytes of the driver's memory (DRM via_submit_prepare_draw)
void dummy_image(const UniDev* m, Image& im) {
    im = {};
    const uint32_t addr = m->reserved + kDummyTexOff;
    im.fm = kTxArgb8888, im.levels = 1, im.bash[0] = addr >> 24, im.basl[0] = addr & 0xffffffu, im.pit[0] = 5u << kPitchExpShift;
}

void widen(Draw& d, uint64_t lo, uint64_t hi) {
    if (lo < d.lo) d.lo = lo;
    if (hi > d.hi) d.hi = hi;
}

// False: nothing to draw, or with `failed` set nothing the hardware can do
bool prepare(UniDev* m, const pipe::State& st, const tnl::Batch& b, Draw& d, bool& failed) {
    const FbDev* dev = &m->base;
    const pipe::Surface &zs = st.zs, none{}, &color = st.ncolor ? st.color[0] : none;
    const pipe::Fixed& ff = *st.ff;
    failed = true;
    uint32_t coff = 0, cpitch = 0, zoff = 0, zpitch = 0, cfmt = 0, zfmt = kZw16;
    if (!color.valid() && !zs.valid()) return pipe_decline(*dev, "draw: no target");
    if (zs.valid()) {
        if ((zs.fmt != PipeFmt::kZ16Unorm && zs.fmt != PipeFmt::kZ24UnormS8Uint) || !surface(dev, zs, zoff, zpitch)) return pipe_decline(*dev, "draw: depth buffer", zs.width);
        zfmt = zs.fmt == PipeFmt::kZ16Unorm ? kZw16 : kZw24;
    }
    if (color.valid()) {
        cfmt = dst_format(color.fmt);
        if (!cfmt) return pipe_decline(*dev, "draw: colour format", static_cast<uint32_t>(color.fmt));
        if (!surface(dev, color, coff, cpitch)) return pipe_decline(*dev, "draw: colour buffer", color.width);
        if (!zs.valid()) zoff = coff, zpitch = cpitch, zfmt = pipe::fmt_info(color.fmt).bytes == 2u ? kZw16 : kZw32; // no depth access
    } else {
        coff = zoff, cpitch = zpitch, cfmt = dst_format(depth_color(zs.fmt)); // depth only: no colour written
    }
    uint32_t w = color.valid() ? color.width : zs.width, h = color.valid() ? color.height : zs.height;
    if (color.valid() && zs.valid()) w = w < zs.width ? w : zs.width, h = h < zs.height ? h : zs.height;
    pipe::Rect clip;
    failed = false;
    if (!clip_rect(st, w, h, clip)) return false;
    // the right and bottom ends of the clip are 2047 at most (VIA_MAX_CLIP)
    if (clip.x + clip.w > kMaxClip || clip.y + clip.h > kMaxClip) {
        note(dev, "pixels past 2047");
        if (clip.x >= kMaxClip || clip.y >= kMaxClip) return false;
        clip.w = clip.x + clip.w > kMaxClip ? kMaxClip - clip.x : clip.w, clip.h = clip.y + clip.h > kMaxClip ? kMaxClip - clip.y : clip.h;
    }
    if (b.fill && (st.rs.flags & abi::kPipeRsPolyStipple)) note(dev, "polygon stipple"); // Mesa never enabled HenSP

    uint32_t* r = d.r.nt;
    r[kNtDbL] = coff & 0xffffffu, r[kNtDbH] = coff >> 24, r[kNtDbFm] = cfmt | cpitch;
    r[kNtZL] = zoff & 0xffffffu, r[kNtZH] = zoff >> 24, r[kNtZType] = zfmt | zpitch | (zs.valid() ? kZOneAsFF : 0u);
    r[kNtClipTB] = clip.y << 12 | (clip.y + clip.h), r[kNtClipLR] = clip.x << 12 | (clip.x + clip.w);
    uint32_t en = 0;

    // colour: blending or the logic operation, the write masks
    const pipe::Blend& bl = st.blend[0];
    const bool dst_alpha = color.valid() && fmt_alpha(color.fmt);
    if (color.valid()) {
        en |= kEnCW;
        r[kNtMask] = (bl.color_mask & 1u ? 0xff0000u : 0u) | (bl.color_mask & 2u ? 0xff00u : 0u) | (bl.color_mask & 4u ? 0xffu : 0u);
        r[kNtRop] = (bl.logic ? logic_rop(bl.logic_op) : kRopCopy) << kRopShift | (bl.color_mask & 8u ? 0xffu : 0u);
        if (bl.color_mask & 8u) en |= kEnAW;
        widen(d, coff, coff + uint64_t{cpitch} * color.height);
    } else {
        r[kNtRop] = kRopCopy << kRopShift;
    }
    if (color.valid() && bl.enable && !bl.logic) {
        bool ok = true;
        const BlendRegs br = blend_regs(bl, st.blend_color, dst_alpha, ok);
        if (!ok) note(dev, "blend factor");
        en |= kEnABL;
        r[kNtBlCsat] = br.csat, r[kNtBlCop] = br.cop, r[kNtBlAsat] = br.asat, r[kNtBlAop] = br.aop;
        r[kNtBlRFCa] = br.rfca, r[kNtBlRFCb] = br.rfcb, r[kNtBlRAa] = br.raa, r[kNtBlRAb] = br.rab;
    }
    if (ff.alpha_func != abi::PipeCompare::kAlways) en |= kEnAT, r[kNtAt] = unorm8(ff.alpha_ref) | compare(ff.alpha_func) << kAtFuncShift;

    // depth and stencil
    const uint64_t zend = zoff + uint64_t{zpitch} * zs.height;
    if (zs.valid() && st.ds.depth_test) {
        en |= kEnZT | (st.ds.depth_write ? kEnZW : 0u);
        r[kNtZMode] = compare(st.ds.depth_func) << kZFuncShift;
        if (st.ds.depth_write) widen(d, zoff, zend);
    }
    if (st.ds.stencil) {
        const pipe::Stencil &f = st.ds.front, &k = st.ds.back;
        if (!zs.valid() || zs.fmt != PipeFmt::kZ24UnormS8Uint) {
            note(dev, "stencil without a stencil buffer");
        } else {
            if (k.func != f.func || k.fail != f.fail || k.zfail != f.zfail || k.zpass != f.zpass || k.ref != f.ref || k.mask != f.mask || k.writemask != f.writemask)
                note(dev, "two-sided stencil");
            if (f.writemask != 0xff) note(dev, "stencil write mask"); // Mesa sets HSTOPMSK to 0xff, what it does is not known
            en |= kEnST;
            r[kNtStRef] = uint32_t{f.ref} << kStRefShift | 0xffu << kStOpMaskShift | f.mask;
            r[kNtStMode] = compare(f.func) << kStFuncShift | static_cast<uint32_t>(f.fail) << kStFailShift | static_cast<uint32_t>(f.zfail) << kStZFailShift |
                           static_cast<uint32_t>(f.zpass);
            widen(d, zoff, zend);
        }
    }

    // textures: the first two units with one are the stages
    const uint32_t units = tnl::tex_units(st);
    uint32_t n = 0;
    for (uint32_t u = 0; u < abi::kPipeFixedUnits; ++u) {
        if (!(units >> u & 1u)) continue;
        const pipe::Texture& t = st.tex[1][u].tex;
        if (!texture_ok(t) || (t.mem.vram & 31u) || t.mem.vram + level_offset(t, t.levels) > dev->vram_bytes) {
            note(dev, "texture of this size or format");
            continue;
        }
        if (n == kTexStages) {
            note(dev, "a third texture unit");
            break;
        }
        d.unit[n] = u;
        texture_regs(dev, st.tex[1][u], d.r.img[n], d.r.tc[n]);
        d.tex_lo[n] = t.mem.vram, d.tex_hi[n] = t.mem.vram + level_offset(t, t.levels);
        const Stage g = combine(ff.unit[u].env, n, u);
        if (!g.exact) note(dev, "texture environment");
        uint32_t* c = d.r.tc[n];
        c[kTcCsat] = g.csat, c[kTcCop] = g.cop, c[kTcMpFog] = kTbMPfogFog, c[kTcAsat] = g.asat;
        c[kTcRCa] = g.rca, c[kTcRCb] = g.rcb, c[kTcRCc] = g.rcc, c[kTcRCbias] = g.rcbias, c[kTcRAa] = g.raa, c[kTcRFog] = g.rfog;
        ++n;
    }
    for (uint32_t s = n; s < kTexStages; ++s) dummy_image(m, d.r.img[s]);
    d.r.stages = n, d.r.smd = n == 2u ? kSmdDual : 0u;
    if (n) en |= kEnTex;

    // the secondary colour and the fog factor travel in Cs, fog and textures need W (Mesa viaChooseVertexState)
    const bool fog = ff.fog != abi::PipeFog::kOff;
    d.spec = pipe::color_sum(ff);
    if (d.spec) en |= kEnCS;
    if (fog) {
        en |= kEnFOG;
        r[kNtFogCL] = u8(ff.fog_color[0]) << 16 | u8(ff.fog_color[1]) << 8 | u8(ff.fog_color[2]);
    }
    r[kNtLP] = 0xffffu, r[kNtLPRF] = 1u;
    r[kNtEnable] = en;
    d.w = n || fog, d.cs = d.spec || fog;
    d.cmdb = kCmdB | kVmX | kVmY | kVmZ | kVmCd | (d.w ? kVmW : 0u) | (d.cs ? kVmCs : 0u) | (n ? kVmS | kVmT : 0u);
    d.words = 4u + (d.w ? 1u : 0u) + (d.cs ? 1u : 0u) + 2u * n;
    return true;
}

// Sections end on an even dword (Mesa QWORD_PAD_RING)
void end_section(UniDev* m) {
    if (m->burst & 4u) data(m, kDummy);
}

void image(UniDev* m, uint32_t s, const Image& im) {
    h2(m, para_tex(s));
    attr(m, kTxFM, im.fm);
    attr(m, kTxL0OS, (im.levels - 1u) << kLvMaxShift);
    for (uint32_t i = 0; i < (im.levels + 5u) / 6u; ++i) attr(m, kTxL0_5WE + i, im.we[i]), attr(m, kTxL0_5HE + i, im.he[i]);
    for (uint32_t i = 0; i < (im.levels + 2u) / 3u; ++i) attr(m, kTxL012BasH + i, im.bash[i]);
    for (uint32_t i = 0; i < im.levels; ++i) attr(m, kTxL0BasL + i, im.basl[i]), attr(m, kTxL0Pit + i, im.pit[i]);
    end_section(m);
}

bool overlaps(uint64_t a0, uint64_t a1, uint64_t b0, uint64_t b1) { return a0 < b1 && b0 < a1; }

// Sends the state the engine does not have; the texture cache is cleared when the textures were written since
void load(UniDev* m, const Draw& d) {
    bool flush = false;
    for (uint32_t s = 0; s < d.r.stages; ++s) flush |= overlaps(d.tex_lo[s], d.tex_hi[s], m->dirty_lo, m->dirty_hi);
    if (flush) m->dirty_lo = ~uint64_t{0}, m->dirty_hi = 0;
    if (m->ctx_valid && !__builtin_memcmp(m->ctx, &d.r, sizeof(d.r))) {
        if (flush) h2(m, kParaTexGeneral), attr(m, kTxSMD, d.r.smd | kSmdCacheClear), attr(m, kTxSMD, d.r.smd);
        return;
    }
    const uint32_t* r = d.r.nt;
    h2(m, kParaNotTex);
    for (uint32_t i = 0; i < kNtRegs; ++i) attr(m, kNtSub[i], r[i]);
    end_section(m);
    for (uint32_t s = 0; s < kTexStages; ++s) image(m, s, d.r.img[s]);
    h2(m, kParaTexGeneral);
    attr(m, kTxSMD, d.r.smd | (flush || !m->ctx_valid ? kSmdCacheClear : 0u));
    attr(m, kTxSMD, d.r.smd);
    h2(m, kParaNotTex);
    attr(m, kHEnable, r[kNtEnable]), attr(m, kHEnable, r[kNtEnable]);
    for (uint32_t s = 0; s < d.r.stages; ++s) {
        h2(m, para_tex(s));
        for (uint32_t i = 0; i < kTcRegs; ++i) attr(m, kTcSub[i], d.r.tc[s][i]);
        end_section(m);
    }
    __builtin_memcpy(m->ctx, &d.r, sizeof(d.r));
    m->ctx_valid = true;
}

// X Y Z [W] Cd [Cs] [S T per stage]; S and T divided by q, W multiplied (Mesa's ptexHack for one unit)
void put_vertex(UniDev* m, const Draw& d, const tnl::Batch& b, uint32_t i) {
    const tnl::Vertex& v = b.vertex(i);
    float q = 1.0f;
    if (d.r.stages) q = b.tex(i, d.unit[0])[3], q = q != 0.0f ? q : 1.0f;
    data(m, fm::bits(v.x)), data(m, fm::bits(v.y)), data(m, fm::bits(fm::clamp(v.z, 0.0f, 1.0f)));
    if (d.w) data(m, fm::bits(v.rhw * q));
    data(m, v.argb);
    if (d.cs) data(m, (d.spec ? v.spec & 0xffffffu : 0u) | (v.spec & 0xff000000u));
    for (uint32_t s = 0; s < d.r.stages; ++s) {
        const float* t = b.tex(i, d.unit[s]);
        data(m, fm::bits(t[0] / q)), data(m, fm::bits(t[1] / q));
    }
}

uint64_t pipe_tex_size(FbDev*, const pipe::Texture& t) {
    if (!flat_target(t.target) || t.depth != 1 || t.samples > 1 || t.width > kMaxSurface || t.height > kMaxSurface) return 0;
    if (t.fmt == PipeFmt::kZ16Unorm || t.fmt == PipeFmt::kZ24UnormS8Uint) return t.levels == 1 ? level_offset(t, 1) : 0;
    if (!tex_format(t.fmt)) return 0;
    if (texture_ok(t)) return level_offset(t, t.levels);
    return t.levels == 1 ? level_offset(t, 1) : 0; // other sizes are render targets only
}

uint64_t pipe_zs_size(FbDev*, PipeFmt fmt, uint32_t, uint32_t h, uint32_t pitch) {
    return fmt == PipeFmt::kZ24UnormS8Uint && !(pitch % 16u) ? uint64_t{pitch} * h : 0;
}

bool tex_rows(UniDev* m, const pipe::Texture& t, uint32_t level, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint8_t* data, bool write) {
    const uint32_t cpp = pipe::fmt_info(t.fmt).bytes, row = w * cpp;
    const uint32_t pitch = t.driver_zs ? (t.pitch ? t.pitch : t.width * cpp) : level_pitch(t, level);
    const uint64_t at = t.mem.vram + (t.driver_zs ? 0u : level_offset(t, level));
    const bool z24 = hw_zs(t);
    if (!h || !w) return true;
    if (level >= t.levels || at + uint64_t{y + h - 1u} * pitch + uint64_t{x + w} * cpp > m->base.vram_bytes) return false;
    hw_wait_idle(&m->base);
    auto* vram = reinterpret_cast<volatile uint8_t*>(m->base.pixels);
    for (uint32_t j = 0; j < h; ++j, data += row) {
        volatile uint8_t* p = vram + at + uint64_t{y + j} * pitch + uint64_t{x} * cpp;
        if (!z24) {
            for (uint32_t k = 0; k < row; ++k)
                if (write) p[k] = data[k];
                else data[k] = p[k];
            continue;
        }
        auto* q = reinterpret_cast<volatile uint32_t*>(p);
        for (uint32_t i = 0; i < w; ++i) {
            uint32_t v;
            __builtin_memcpy(&v, data + 4u * i, 4);
            if (write) q[i] = abi::cpu_to_le32(z24_to_hw(v));
            else v = z24_from_hw(abi::le32_to_cpu(q[i])), __builtin_memcpy(data + 4u * i, &v, 4);
        }
    }
    if (write) mark_written(m, at, at + uint64_t{y + h} * pitch);
    uc_mb();
    return true;
}

bool pipe_tex_write(FbDev* self, const pipe::Texture& t, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w, uint32_t h, const void* data) {
    return !layer && tex_rows(dev_of(self), t, level, x, y, w, h, const_cast<uint8_t*>(static_cast<const uint8_t*>(data)), true);
}

bool pipe_tex_read(FbDev* self, const pipe::Texture& t, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w, uint32_t h, void* data) {
    return !layer && tex_rows(dev_of(self), t, level, x, y, w, h, static_cast<uint8_t*>(data), false);
}

// Copies of one format and size by the 2D engine; the engine's Z24S8 is no linear depth
bool pipe_blit(FbDev* self, const pipe::Surface& ds, const pipe::Rect& dr, const pipe::Surface& ss, const pipe::Rect& sr, abi::PipeFilter, bool mirror_x,
               bool mirror_y) {
    UniDev* m = dev_of(self);
    uint32_t dst, dp, src, sp;
    const uint32_t cpp = pipe::fmt_info(ds.fmt).bytes;
    if (mirror_x || mirror_y || ds.fmt != ss.fmt || dr.w != sr.w || dr.h != sr.h || hw_zs(ds) || hw_zs(ss)) return pipe_decline(*self, "blit: scaled, mirrored or converting");
    if ((cpp != 1u && cpp != 2u && cpp != 4u) || pipe::fmt_info(ds.fmt).compressed || !surface(self, ds, dst, dp) || !surface(self, ss, src, sp))
        return pipe_decline(*self, "blit: layout");
    if (m->base.hw_lost) return pipe_decline(*self, "blit: engine lost");
    if (!dr.w || !dr.h) return true;
    if (!rect_ok(m, dst, dp, cpp, dr.x, dr.y, dr.w, dr.h) || !rect_ok(m, src, sp, cpp, sr.x, sr.y, sr.w, sr.h)) return pipe_decline(*self, "blit: size");
    if (dst != src || dp != sp) {
        const uint64_t d0 = dst + uint64_t{dr.y} * dp, d1 = dst + uint64_t{dr.y + dr.h} * dp, s0 = src + uint64_t{sr.y} * sp, s1 = src + uint64_t{sr.y + sr.h} * sp;
        if (overlaps(d0, d1, s0, s1)) return pipe_decline(*self, "blit: overlap of two surfaces");
    }
    copy(m, dst, dp, dr.x, dr.y, src, sp, sr.x, sr.y, sr.w, sr.h, cpp);
    return true;
}

void pipe_caps(FbDev*, abi::PipeCaps& c) {
    c.level = static_cast<uint32_t>(abi::PipeLevel::kFixed), c.features = abi::kPipeFeatHw;
    c.max_tex_size = 1u << kMaxTexLog2, c.max_fs_units = kTexStages, c.max_targets = 1, c.max_attribs = pipe::kMaxAttribs;
    c.max_point_size = c.max_line_width = fm::bits(64.0f);
    auto bit = [](auto e) { return 1u << static_cast<uint32_t>(e); };
    c.env_ops = bit(PipeEnvOp::kReplace) | bit(PipeEnvOp::kModulate) | bit(PipeEnvOp::kAdd) | bit(PipeEnvOp::kAddSigned) | bit(PipeEnvOp::kInterpolate) |
                bit(PipeEnvOp::kSubtract);
    c.blend_src = 0x7fff, c.blend_dst = 0x3fff, c.blend_eqs = 0x1f, c.stencil_ops = 0xff;
    c.tex_wraps = bit(abi::PipeWrap::kRepeat) | bit(abi::PipeWrap::kMirroredRepeat) | bit(abi::PipeWrap::kClampToEdge) | bit(abi::PipeWrap::kClamp);
    c.fixed_flags = abi::kPipeFixedColorMask | abi::kPipeFixedLogicOp | abi::kPipeFixedSepAlpha;
    c.target_align = 8; // pitches of 16 bytes
}

uint32_t pipe_fmt_caps(FbDev*, PipeFmt f) {
    uint32_t c = pipe::fmt_is_vertex(f) ? abi::kFmtCapVertex : 0u; // the CPU reads vertices
    if (tex_format(f)) c |= abi::kFmtCapFilter | (pipe::fmt_texture_by_caps(f) ? abi::kFmtCapTexture : 0u);
    if (dst_format(f)) c |= abi::kFmtCapRender | abi::kFmtCapBlend;
    return f == PipeFmt::kZ16Unorm || f == PipeFmt::kZ24UnormS8Uint ? c | abi::kFmtCapRender : c;
}

// A clear with masks the byte masks of the 2D engine do not have: on the CPU, once the engine is idle
void cpu_clear(UniDev* m, uint32_t off, uint32_t pitch, uint32_t cpp, const pipe::Rect& r, uint32_t value, uint32_t keep) {
    hw_wait_idle(&m->base);
    auto* vram = reinterpret_cast<volatile uint8_t*>(m->base.pixels);
    for (uint32_t y = r.y; y < r.y + r.h; ++y)
        for (uint32_t x = r.x; x < r.x + r.w; ++x) {
            volatile uint8_t* p = vram + off + uint64_t{y} * pitch + uint64_t{x} * cpp;
            if (cpp == 2u) {
                auto* q = reinterpret_cast<volatile uint16_t*>(p);
                *q = abi::cpu_to_le16(static_cast<uint16_t>((abi::le16_to_cpu(*q) & keep) | (value & ~keep)));
            } else {
                auto* q = reinterpret_cast<volatile uint32_t*>(p);
                *q = abi::cpu_to_le32((abi::le32_to_cpu(*q) & keep) | (value & ~keep));
            }
        }
    uc_mb();
    pipe_cpu_done(m->base, "clear: write mask");
}

// Bytes of a pixel the write mask touches; whole: none of them partly
uint32_t byte_mask(uint32_t write, uint32_t cpp, bool& whole) {
    uint32_t m = 0;
    whole = true;
    for (uint32_t i = 0; i < cpp; ++i) {
        const uint32_t b = write >> (8u * i) & 0xffu;
        whole &= b == 0u || b == 0xffu;
        if (b) m |= 1u << i;
    }
    return m;
}

void clear_rect(UniDev* m, uint32_t off, uint32_t pitch, uint32_t cpp, const pipe::Rect& r, uint32_t value, uint32_t write) {
    const uint32_t all = cpp == 2u ? 0xffffu : ~0u;
    write &= all;
    if (!write) return;
    bool whole;
    const uint32_t bytes = byte_mask(write, cpp, whole);
    // 16 bpp fills write whole pixels
    if (!whole || (cpp == 2u && bytes != 3u)) return cpu_clear(m, off, pitch, cpp, r, value, ~write & all);
    fill(m, off, pitch, cpp, r.x, r.y, r.w, r.h, value, cpp == 2u ? 0xfu : bytes);
}

} // namespace

// Engine and CPU writes since the texture cache was cleared
void mark_written(UniDev* m, uint64_t lo, uint64_t hi) {
    if (lo < m->dirty_lo) m->dirty_lo = lo;
    if (hi > m->dirty_hi) m->dirty_hi = hi;
}

// One W for both stages: their q differ
bool two_q(const Draw& d, const tnl::Batch& b) {
    for (uint32_t i = 0; d.r.stages == 2u && i < b.verts; ++i)
        if (b.tex(i, d.unit[0])[3] != b.tex(i, d.unit[1])[3]) return true;
    return false;
}

bool draw_tris(FbDev* self, const pipe::State& st, const tnl::Batch& b) {
    UniDev* m = dev_of(self);
    if (m->base.hw_lost) return pipe_decline(*self, "draw: engine lost");
    Draw d;
    bool failed;
    if (!prepare(m, st, b, d, failed)) return !failed;
    if (b.verts < 3u) return true;
    if (two_q(d, b)) note(self, "projective texture coordinates of two units");
    load(m, d);
    const uint32_t cmda = kCmdA | kPmTri | kShadeGouraud, end = cmda | kPlEnd | kValidN | kFire;
    const uint32_t per = kPrimBytes / (4u * d.words) / 3u * 3u, total = b.verts / 3u * 3u;
    for (uint32_t i = 0; i < total;) {
        const uint32_t n = total - i < per ? total - i : per;
        h2(m, kParaNotTex), data(m, kDummy), data(m, kPrimMark);
        h2(m, kParaCmdVdata), data(m, d.cmdb), data(m, cmda);
        for (uint32_t k = 0; k < n; ++k) put_vertex(m, d, b, i + k);
        data(m, end);
        if (m->burst & 4u) data(m, end); // the list ends on an even dword, a repeated end pads
        i += n;
    }
    if (d.hi) mark_written(m, d.lo, d.hi);
    return true;
}

bool pipe_clear(FbDev* self, pipe::State& st, const pipe::Clear& c) {
    UniDev* m = dev_of(self);
    const bool all = c.mask & abi::kPipeClearNoMasks;
    uint32_t off, pitch;
    pipe::Rect r;
    if (m->base.hw_lost) return pipe_decline(*self, "clear: engine lost");
    if (const pipe::Surface& s = st.color[0]; (c.mask & abi::kPipeClearColor) && st.ncolor && s.valid()) {
        if (!dst_format(s.fmt) || !surface(self, s, off, pitch)) return pipe_decline(*self, "clear: colour buffer", s.width);
        auto field = [&c](uint32_t i, float max) { return static_cast<uint32_t>(fm::iround(fm::clamp(c.color[i], 0.0f, 1.0f) * max)); };
        uint32_t px = pack_constant(c.color);
        if (s.fmt == PipeFmt::kB5G6R5Unorm) px = field(0, 31.0f) << 11 | field(1, 63.0f) << 5 | field(2, 31.0f);
        else if (s.fmt == PipeFmt::kB5G5R5A1Unorm) px = field(3, 1.0f) << 15 | field(0, 31.0f) << 10 | field(1, 31.0f) << 5 | field(2, 31.0f);
        else if (s.fmt == PipeFmt::kB4G4R4A4Unorm) px = field(3, 15.0f) << 12 | field(0, 15.0f) << 8 | field(1, 15.0f) << 4 | field(2, 15.0f);
        if (clip_rect(st, s.width, s.height, r)) {
            uint32_t write = plane_mask(s.fmt, all ? 15u : st.blend[0].color_mask);
            clear_rect(m, off, pitch, pipe::fmt_info(s.fmt).bytes, r, px, write);
            mark_written(m, off, off + uint64_t{pitch} * s.height);
        }
    }
    const pipe::Surface& s = st.zs;
    const bool depth = (c.mask & abi::kPipeClearDepth) && (all || st.ds.depth_write);
    const bool stencil = (c.mask & abi::kPipeClearStencil) && s.fmt == PipeFmt::kZ24UnormS8Uint;
    const uint8_t smask = all ? 0xffu : st.ds.front.writemask;
    if (s.valid() && (depth || (stencil && smask))) {
        if (!surface(self, s, off, pitch)) return pipe_decline(*self, "clear: depth buffer", s.width);
        if (!clip_rect(st, s.width, s.height, r)) return true;
        if (s.fmt == PipeFmt::kZ16Unorm) {
            if (depth) clear_rect(m, off, pitch, 2, r, static_cast<uint32_t>(fm::iround(fm::clamp(c.depth, 0.0f, 1.0f) * 65535.0f)), 0xffffu);
        } else {
            const uint32_t z = static_cast<uint32_t>(fm::clamp(c.depth, 0.0f, 1.0f) * 16777215.0f + 0.5f);
            clear_rect(m, off, pitch, 4, r, z << 8 | c.stencil, (depth ? 0xffffff00u : 0u) | (stencil ? smask : 0u));
        }
        mark_written(m, off, off + uint64_t{pitch} * s.height);
    }
    return true;
}

// FbDev::fixed_exact: the notes of prepare, except closest modes of common paths (docs/gpu-3d-interface.md)
bool fixed_exact(FbDev* self, const pipe::State& st) {
    static const char* const kKept[] = {"GL_CLAMP with linear filtering", nullptr};
    return fixed_exact_by_notes(*self, [&] {
        const tnl::Batch b; // filled polygons: the stipple applies
        Draw d;
        bool failed;
        prepare(reinterpret_cast<UniDev*>(self), st, b, d, failed);
        self->fixed_batch_check = d.r.stages == 2u;
    }, kKept);
}

// FbDev::fixed_batch_exact: the notes of the vertices of b
bool fixed_batch_exact(FbDev* self, const pipe::State& st, const tnl::Batch& b) {
    Draw d;
    bool failed, on = false;
    fixed_exact_by_notes(*self, [&] { on = prepare(reinterpret_cast<UniDev*>(self), st, b, d, failed); });
    return !on || !two_q(d, b) || pipe_decline(*self, "projective texture coordinates of two units");
}

// FbDev::cpu_tex_view: levels after each other in rows; depth above the stencil byte is not a format of the CPU
bool cpu_tex_view(FbDev* self, const pipe::Texture& t, uint32_t level, pipe::TexelView& v) {
    if (!t.driver_layout || hw_zs(t) || !flat_target(t.target) || level >= t.levels) return false;
    v.off = t.mem.vram + level_offset(t, level), v.pitch = level_pitch(t, level), v.fmt = t.fmt;
    v.width = level_dim(t.width, level), v.height = level_dim(t.height, level), v.slice = uint64_t{v.pitch} * v.height;
    return v.off + v.slice <= self->vram_bytes;
}

void init_pipe(FbDev& b) {
    b.pipe_caps = pipe_caps, b.pipe_fmt_caps = pipe_fmt_caps;
    b.pipe_tex_size = pipe_tex_size, b.pipe_tex_write = pipe_tex_write, b.pipe_tex_read = pipe_tex_read, b.pipe_zs_size = pipe_zs_size;
    b.pipe_clear = pipe_clear, b.pipe_blit = pipe_blit, b.draw_tris = draw_tris;
    b.fixed_exact = fixed_exact, b.fixed_batch_exact = fixed_batch_exact, b.cpu_tex_view = cpu_tex_view;
    b.hw_stencil = true;
    // Mesa clipped all vertices to the viewport: what the engine does with others is not known
    b.tnl_coord_min = 0.0f, b.tnl_coord_max = kCoordMax;
}

} // namespace fb::unichrome
