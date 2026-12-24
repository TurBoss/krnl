// 3Dlabs GLINT: fixed-function triangles through the Gamma's Delta unit, a GLINT Delta or the host's setup (500TX
// PRM appendix F), depth, stencil and the MX's textures in the local buffer, clears. Register use from Mesa
// gamma_state.c / gamma_tex*.c and the Linux glint packets; nothing of it was tried on hardware.
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "core/fixed.h"
#include "core/shader/fmath.h"
#include "drivers/3dlabs-common/setup.h"
#include "drivers/3dlabs-common/tex_env.h"
#include "drivers/3dlabs-glint/gl_internal.h"
#include "drivers/common/tnl.h"

namespace fb::gl {

namespace {

using namespace glint;
using namespace fixed;
namespace fm = gpu::fmath;
using abi::PipeBlendEq;
using abi::PipeBlendFactor;
using abi::PipeCompare;
using abi::PipeEnvOp;
using abi::PipeEnvOperand;
using abi::PipeEnvSrc;
using abi::PipeStencilOp;
using abi::PipeWrap;

constexpr uint32_t kMaxTex = 2048;
constexpr float kDeltaCoord = 32767.0f;

template <typename E> constexpr uint32_t bit(E e) { return 1u << static_cast<uint32_t>(e); }
uint32_t dim(uint32_t v, uint32_t l) { return v >> l ? v >> l : 1u; }

bool depth_fmt(const GlDev* d, PipeFmt f) { return f == PipeFmt::kZ16Unorm || (f == PipeFmt::kZ24UnormS8Uint && d->lb_z24); }
// The MX draws 32-bit colour with alpha (AlphaBlendMode ColorFmt 8888). Texels keep that word order with ColorOrder
// RGB as on the Permedia; Mesa gamma swapped R and B, never tried

bool color_fmt(PipeFmt f) { return f == PipeFmt::kB8G8R8A8Unorm; }
bool tex_fmt(PipeFmt f) { return f == PipeFmt::kB8G8R8A8Unorm; }
uint32_t rows_of(const GlDev* d, uint32_t h) { return dual(d) ? (h + 1) / 2 : h; }

// --- local buffer: textures and depth ---

// Level offsets in LB pixels from the texture start: one texel per LB pixel, levels back to back
uint64_t level_texels(const pipe::Texture& t, uint32_t level) {
    uint64_t at = 0;
    for (uint32_t l = 0; l < level; ++l) at += uint64_t{dim(t.width, l)} * dim(t.height, l);
    return at;
}

uint64_t gl_tex_size(FbDev* self, const pipe::Texture& t) {
    // normalized coordinates only; drawing into a texture would need the frame buffer
    const bool flat = t.target == abi::PipeTexTarget::k2D || t.target == abi::PipeTexTarget::k1D;
    if (!self->high_end || !flat || t.depth != 1 || t.samples > 1 || !tex_fmt(t.fmt) || !t.width || !t.height ||
        t.width > kMaxTex || t.height > kMaxTex || t.levels > kMaxLevels || !pow2(t.width) || !pow2(t.height) ||
        (t.use & (abi::kTexUseTarget | abi::kTexUseScanout | abi::kTexUseStorage)))
        return 0;
    return level_texels(t, t.levels) * kLbPixelBytes;
}

// TextureData words into consecutive LB pixels from addr (Linux glint_pkt_texupload); data null: zeros
bool lb_stream(GlDev* d, uint32_t addr, const uint8_t* data, uint32_t n) {
    if (d->engine_3d) emit_reset(d);
    d->engine_dirty = true;
    if (!room(d, 2 * 3)) return false;
    reg(d, kWaitForCompletion, 0), reg(d, kLbWindowBase, addr), reg(d, kTextureDownloadOffset, 0);
    for (uint32_t done = 0; done < n;) {
        const uint32_t most = ring_max_words(d->ring) - 1, k = n - done < most ? n - done : most;
        if (!room(d, k + 1)) return false;
        ring_put(d->ring, hold(kTextureData, k));
        for (uint32_t i = 0; i < k; ++i) ring_put(d->ring, data ? abi::rd_le32(data + size_t{done + i} * 4) : 0u);
        done += k;
    }
    if (!room(d, 2 * 2)) return false;
    reg(d, kWaitForCompletion, 0), reg(d, kLbWindowBase, 0);
    return true;
}

bool gl_tex_write(FbDev* self, const pipe::Texture& t, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w,
                  uint32_t h, const void* data) {
    GlDev* d = dev_of(self);
    uint32_t base;
    const uint32_t lw = dim(t.width, level), lh = dim(t.height, level);
    if (layer || !t.driver_layout || !tex_fmt(t.fmt) || level >= t.levels || x + w > lw || y + h > lh || !lb_addr(d, t.mem.vram, base))
        return false;
    base += static_cast<uint32_t>(level_texels(t, level));
    const auto* src = static_cast<const uint8_t*>(data);
    // whole rows in one stream, else row by row
    if (!x && w == lw) {
        if (!lb_stream(d, base + y * lw, src, w * h)) return false;
    } else {
        for (uint32_t r = 0; r < h; ++r)
            if (!lb_stream(d, base + (y + r) * lw + x, src + size_t{r} * w * 4, w)) return false;
    }
    ++d->tex_uploads;
    (void)ring_kick(d->ring);
    return true;
}

// The engine alone reaches the local buffer: no texel or depth reads by the CPU
bool gl_tex_read(FbDev*, const pipe::Texture&, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, void*) { return false; }

bool lb_fill(GlDev* d, const Target& t, PipeFmt fmt, const pipe::Rect& r, bool z, uint32_t depth, uint32_t smask, uint32_t sval);

// Zeros in n LB pixels from addr by depth and stencil fills of rows (no TextureData without the MX's texture unit)
bool lb_zero(GlDev* d, uint32_t addr, uint32_t n) {
    constexpr uint32_t kRow = 1024, kRows = 1024;
    const PipeFmt fmt = d->lb_z24 ? PipeFmt::kZ24UnormS8Uint : PipeFmt::kZ16Unorm;
    while (n) {
        const uint32_t rows = n / kRow < kRows ? n / kRow : kRows, w = rows ? kRow : n;
        const Target t{addr, kRow, 4, w, rows ? rows : 1};
        if (!lb_fill(d, t, fmt, pipe::Rect{0, 0, w, t.h}, true, 0, d->lb_z24 ? 255u : 0u, 0)) return false;
        addr += w * t.h, n -= w * t.h;
    }
    return true;
}

bool gl_high_write(FbDev* self, uint64_t off, const void* src, uint32_t bytes) {
    GlDev* d = dev_of(self);
    uint32_t addr;
    if (src || bytes % kLbPixelBytes || !lb_addr(d, off, addr) || off + bytes > self->high_end) return false;
    if (!(tex_hw(d) ? lb_stream(d, addr, nullptr, bytes / kLbPixelBytes) : lb_zero(d, addr, bytes / kLbPixelBytes))) return false;
    (void)ring_kick(d->ring);
    return true;
}
bool gl_high_read(FbDev*, uint64_t, void*, uint32_t) { return false; }

// Depth buffers in LB rows of the colour buffers' engine width; with two MX each holds half of the rows
uint64_t gl_zs_size(FbDev* self, PipeFmt f, uint32_t w, uint32_t h, uint32_t) {
    const GlDev* d = dev_of(self);
    const uint32_t p = eng_pitch(d, w);
    if (!depth_fmt(d, f) || !p || !self->high_end) return 0;
    return uint64_t{p} * rows_of(d, h) * kLbPixelBytes;
}

// --- targets ---

constexpr uint32_t kEngineRows = 1; // ColorSurf::tiling of gl_color_layout

bool color_target(const GlDev* d, const pipe::Surface& s, Target& t) {
    if ((s.tiling && s.tiling != kEngineRows) || s.samples > 1 || !s.pitch || s.driver_zs) return false;
    return fb_target(d, s.mem.vram, s.pitch, pipe::fmt_info(s.fmt).bytes, s.width, s.height, t);
}

bool depth_target(const GlDev* d, const pipe::Surface& s, Target& t) {
    uint32_t addr, code;
    t = Target{0, eng_pitch(d, s.width), 4, s.width, s.height};
    if (!s.driver_zs || !lb_addr(d, s.mem.vram, addr) || !t.pitch || !mx_pp(t.pitch, code)) return false;
    t.base = addr;
    return s.mem.vram + uint64_t{t.pitch} * rows_of(d, s.height) * kLbPixelBytes <= d->base.high_end;
}

uint32_t lb_format(PipeFmt f) { return f == PipeFmt::kZ24UnormS8Uint ? kLbfDepth24 | kLbfStencil8 | kLbfStencilPos24 : kLbfDepth16; }

// --- clears ---

// Depth and stencil from their registers into the local buffer; a field kept is read back and written unchanged
bool lb_fill(GlDev* d, const Target& t, PipeFmt fmt, const pipe::Rect& r, bool z, uint32_t depth, uint32_t smask, uint32_t sval) {
    uint32_t pp;
    if (!mx_pp(t.pitch, pp)) return false;
    const bool z24 = fmt == PipeFmt::kZ24UnormS8Uint;
    if (d->engine_3d) emit_reset(d);
    d->engine_dirty = true;
    if (!room(d, 2 * 22)) return false;
    reg(d, kScissorMode, 0), reg(d, kFbWriteMode, 0), reg(d, kFbReadMode, 0), reg(d, kLbWindowBase, t.base);
    reg(d, kLbReadMode, pp | kLbReadDst | (dual(d) ? kLbScanline2 : 0u)); // the fields kept, and the tests read
    reg(d, kLbReadFormat, lb_format(fmt)), reg(d, kLbWriteFormat, lb_format(fmt)), reg(d, kLbWriteMode, kLbWriteEnable);
    reg(d, kWindow, 0), reg(d, kDepth, depth);
    reg(d, kDepthMode, kDepthEnable | (z ? kDepthWrite : 0u) | 2u << 2 | static_cast<uint32_t>(PipeCompare::kAlways) << kDepthFuncShift);
    const uint32_t replace = static_cast<uint32_t>(PipeStencilOp::kReplace);
    reg(d, kStencilMode, z24 ? kStencilEnable | kStencilWidth8 | replace << kStencilPassShift | replace << kStencilZFailShift |
                                   replace << kStencilFailShift | static_cast<uint32_t>(PipeCompare::kAlways) << kStencilFuncShift
                             : 0u);
    reg(d, kStencilData, sval | 0xffu << 8 | smask << 16);
    reg(d, kStartXDom, r.x << 16), reg(d, kStartXSub, (r.x + r.w) << 16), reg(d, kStartY, r.y << 16), reg(d, kCount, r.h);
    reg(d, kdXDom, 0), reg(d, kdXSub, 0), reg(d, kdY, 1u << 16), reg(d, kRender, kRenderTrapezoid);
    if (!room(d, 2 * 4)) return false;
    reg(d, kLbWriteMode, 0), reg(d, kDepthMode, 0), reg(d, kStencilMode, 0), reg(d, kLbReadMode, 0);
    return true;
}

bool gl_clear(FbDev* self, pipe::State& st, const pipe::Clear& c) {
    GlDev* d = dev_of(self);
    const bool all = c.mask & abi::kPipeClearNoMasks;
    Target t;
    pipe::Rect r;
    if (const pipe::Surface& s = st.color[0]; (c.mask & abi::kPipeClearColor) && st.ncolor && s.valid()) {
        if (!color_target(d, s, t)) return pipe_decline(*self, "clear: colour", s.width);
        const uint32_t mask = plane_mask(s.fmt, all ? 15u : st.blend[0].color_mask);
        if (mask && clip_rect(st, s.width, s.height, r) && !fill(d, t, r, pack_constant(c.color), mask))
            return pipe_decline(*self, "clear: colour fill", s.width);
    }
    if (const pipe::Surface& s = st.zs; (c.mask & (abi::kPipeClearDepth | abi::kPipeClearStencil)) && s.valid()) {
        if (!depth_target(d, s, t)) return pipe_decline(*self, "clear: depth", s.width);
        const bool z16 = s.fmt == PipeFmt::kZ16Unorm, z = (c.mask & abi::kPipeClearDepth) && (all || st.ds.depth_write);
        const double depth = static_cast<double>(fm::clamp(c.depth, 0.0f, 1.0f));
        const uint32_t v = static_cast<uint32_t>(depth * (z16 ? 65535.0 : 16777215.0) + 0.5);
        const uint32_t smask = !z16 && (c.mask & abi::kPipeClearStencil) ? (all ? 255u : st.ds.front.writemask & 255u) : 0u;
        if ((z || smask) && clip_rect(st, s.width, s.height, r) && !lb_fill(d, t, s.fmt, r, z, v, smask, c.stencil & 255u))
            return pipe_decline(*self, "clear: depth fill", s.width);
    }
    (void)ring_kick(d->ring);
    return true;
}

// --- derived state ---

uint32_t src_factor(const FbDev* dev, PipeBlendFactor f) {
    using F = PipeBlendFactor;
    switch (f) {
    case F::kZero: return 0;
    case F::kOne: return 1;
    case F::kDstColor: return 2;
    case F::kOneMinusDstColor: return 3;
    case F::kSrcAlpha: return 4;
    case F::kOneMinusSrcAlpha: return 5;
    case F::kDstAlpha: return 6;
    case F::kOneMinusDstAlpha: return 7;
    case F::kSrcAlphaSaturate: return 8;
    default: note(dev, "blend factor"); return 1;
    }
}
uint32_t dst_factor(const FbDev* dev, PipeBlendFactor f) {
    using F = PipeBlendFactor;
    switch (f) {
    case F::kZero: return 0;
    case F::kOne: return 1;
    case F::kSrcColor: return 2;
    case F::kOneMinusSrcColor: return 3;
    case F::kSrcAlpha: return 4;
    case F::kOneMinusSrcAlpha: return 5;
    case F::kDstAlpha: return 6;
    case F::kOneMinusDstAlpha: return 7;
    default: note(dev, "blend factor"); return 0;
    }
}

// AlphaBlendMode of GL 1.1: one pair of factors for colour and alpha, added (Mesa gammaUpdateAlphaMode)
uint32_t blend_mode(const FbDev* dev, const pipe::Blend& b) {
    using F = PipeBlendFactor;
    if (!b.enable || (b.src_rgb == F::kOne && b.dst_rgb == F::kZero && b.src_a == F::kOne && b.dst_a == F::kZero)) return 0;
    if (b.eq_rgb != PipeBlendEq::kAdd || b.eq_a != PipeBlendEq::kAdd) note(dev, "blend equation");
    if (b.src_a != b.src_rgb || b.dst_a != b.dst_rgb) note(dev, "separate alpha blend factors");
    return kAbEnable | src_factor(dev, b.src_rgb) << kAbSrcShift | dst_factor(dev, b.dst_rgb) << kAbDstShift | kAbRgb;
}

uint32_t stencil_op(const FbDev* dev, PipeStencilOp op) {
    switch (op) {
    case PipeStencilOp::kIncrWrap: note(dev, "stencil operation"); return static_cast<uint32_t>(PipeStencilOp::kIncrSat);
    case PipeStencilOp::kDecrWrap: note(dev, "stencil operation"); return static_cast<uint32_t>(PipeStencilOp::kDecrSat);
    default: return static_cast<uint32_t>(op);
    }
}

// TextureColorMode of the unit's environment: the GL 1.1 modes REPLACE, MODULATE, DECAL and BLEND (Mesa gammaSetTexEnv)
uint32_t tex_env(const FbDev* dev, const abi::PipeTexEnv& e, uint32_t unit) {
    using O = PipeEnvOperand;
    using S = PipeEnvSrc;
    auto op = [](uint32_t v, PipeEnvOp o) { return v == static_cast<uint32_t>(o); };
    auto pair = [&](const uint32_t* src, const uint32_t* operand, O o) {
        return (env_is(src[0], operand[0], S::kTexture, o, unit) && env_is(src[1], operand[1], S::kPrevious, o, unit)) ||
               (env_is(src[1], operand[1], S::kTexture, o, unit) && env_is(src[0], operand[0], S::kPrevious, o, unit));
    };
    const bool shift = e.shift_rgb || e.shift_a;
    const bool c_tex = op(e.op_rgb, PipeEnvOp::kReplace) && env_is(e.src_rgb[0], e.operand_rgb[0], S::kTexture, O::kColor, unit);
    const bool c_mod = op(e.op_rgb, PipeEnvOp::kModulate) && pair(e.src_rgb, e.operand_rgb, O::kColor);
    const bool c_lerp = op(e.op_rgb, PipeEnvOp::kInterpolate) && env_is(e.src_rgb[1], e.operand_rgb[1], S::kPrevious, O::kColor, unit);
    const bool c_decal = c_lerp && env_is(e.src_rgb[0], e.operand_rgb[0], S::kTexture, O::kColor, unit) &&
                         env_is(e.src_rgb[2], e.operand_rgb[2], S::kTexture, O::kAlpha, unit);
    const bool c_blend = c_lerp && env_is(e.src_rgb[0], e.operand_rgb[0], S::kConstant, O::kColor, unit) &&
                         env_is(e.src_rgb[2], e.operand_rgb[2], S::kTexture, O::kColor, unit);
    const bool a_tex = op(e.op_a, PipeEnvOp::kReplace) && env_is(e.src_a[0], e.operand_a[0], S::kTexture, O::kAlpha, unit);
    const bool a_frag = op(e.op_a, PipeEnvOp::kReplace) && env_is(e.src_a[0], e.operand_a[0], S::kPrevious, O::kAlpha, unit);
    const bool a_mod = op(e.op_a, PipeEnvOp::kModulate) && pair(e.src_a, e.operand_a, O::kAlpha);
    if (!shift && c_tex && a_tex) return kTcmReplace;
    if (!shift && c_mod && a_mod) return kTcmModulate;
    if (!shift && c_decal && a_frag) return kTcmDecal;
    if (!shift && c_blend && a_mod) return kTcmBlend;
    note(dev, "texture environment");
    return c_tex ? kTcmReplace : kTcmModulate;
}

// The clamp reads the edge texel: GL_CLAMP only without linear filtering
uint32_t wrap_code(const FbDev* dev, PipeWrap w, bool linear) {
    switch (w) {
    case PipeWrap::kRepeat: return kWrapRepeat;
    case PipeWrap::kMirroredRepeat: return kWrapMirror;
    case PipeWrap::kClampToEdge: return kWrapClamp;
    case PipeWrap::kClamp:
        if (linear) note(dev, "wrap mode");
        return kWrapClamp;
    default: note(dev, "wrap mode"); return kWrapClamp;
    }
}

// The texture of the first enabled unit, false if the MX cannot sample it
bool texture(const GlDev* d, const pipe::State& st, uint32_t unit, TexUnit& u) {
    const FbDev* dev = &d->base;
    const pipe::TexBinding& tb = st.tex[1][unit];
    const pipe::Texture& t = tb.tex;
    uint32_t addr;
    if (!t.driver_layout || !tex_fmt(t.fmt) || !lb_addr(d, t.mem.vram, addr)) return false;
    const uint32_t first = t.base_level < t.levels ? t.base_level : t.levels - 1;
    const uint32_t last = t.max_level < t.levels - 1 ? t.max_level : t.levels - 1;
    const pipe::Sampler& s = tb.samp;
    // no level of detail clamps: a largest one of 0 or below is the magnification filter of the first level
    const bool mag_only = s.max_lod <= 0.0f;
    const bool mip = s.mip != abi::PipeMipFilter::kNone && last > first && !mag_only;
    if (mip && s.max_lod < static_cast<float>(last - first)) note(dev, "level of detail range");
    u = TexUnit{};
    u.unit = unit, u.wl = log2_floor(dim(t.width, first)), u.hl = log2_floor(dim(t.height, first));
    u.one_d = t.target == abi::PipeTexTarget::k1D;
    u.levels = mip ? (last - first + 1 < kTxBaseAddrs ? last - first + 1 : kTxBaseAddrs) : 1;
    for (uint32_t l = 0; l < kMaxLevels; ++l)
        u.addr[l] = (addr + static_cast<uint32_t>(level_texels(t, first + (l < u.levels ? l : u.levels - 1)))) << kTxBaseShift;
    if (s.lod_bias != 0.0f || s.min_lod > 0.0f) note(dev, "level of detail range");
    const bool lin = (mag_only ? s.mag : s.min) == abi::PipeFilter::kLinear, any_lin = lin || s.mag == abi::PipeFilter::kLinear;
    const uint32_t ws = wrap_code(dev, s.wrap[0], any_lin), wt = wrap_code(dev, s.wrap[1], any_lin);
    const uint32_t min = !mip ? (lin ? 1u : 0u) : s.mip == abi::PipeMipFilter::kNearest ? (lin ? 4u : 2u) : (lin ? 5u : 3u);
    u.tam = kTamEnable | kTam3D | kTamDy | kTam2D | ws << kTamSWrapShift | wt << kTamTWrapShift | u.wl << kTamWidthShift |
            u.hl << kTamHeightShift | (mip ? kTamLod : 0u);
    u.trm = kTrmEnable | kTrmCache | kTrmDepth32 | kTrm2D | u.wl << kTrmWidthShift | u.hl << kTrmHeightShift |
            ws << kTrmUWrapShift | wt << kTrmVWrapShift | min << kTrmMinShift | (mip ? kTrmMipmap : 0u) |
            (s.mag == abi::PipeFilter::kLinear ? kTrmMagLinear : 0u);
    const abi::PipeTexEnv& e = st.ff->unit[unit].env;
    u.tcm = kTcmEnable | kTcmRgba | tex_env(dev, e, unit);
    u.env_color = pack_constant(e.constant);
    return true;
}

bool prepare_uncached(GlDev* d, const pipe::State& st, const tnl::Batch& b, Draw& o, bool& failed) {
    const FbDev* dev = &d->base;
    const pipe::Surface &cs = st.color[0], &zs = st.zs;
    o = Draw{};
    failed = true;
    o.color = st.ncolor && cs.valid();
    const bool zuse = zs.valid() && (st.ds.depth_test || st.ds.stencil);
    if (o.color && !color_fmt(cs.fmt)) return pipe_decline(*dev, "draw: colour format", static_cast<uint32_t>(cs.fmt));
    if (o.color && !color_target(d, cs, o.fb)) return pipe_decline(*dev, "draw: colour buffer layout", cs.width);
    if (zuse && !depth_fmt(d, zs.fmt)) return pipe_decline(*dev, "draw: depth format", static_cast<uint32_t>(zs.fmt));
    if (zuse && !depth_target(d, zs, o.lb)) return pipe_decline(*dev, "draw: depth buffer outside the local buffer", zs.width);
    if (!o.color && !zs.valid()) return pipe_decline(*dev, "draw: no target");
    failed = false;
    if (!o.color && !zuse) return false;
    uint32_t w = o.color ? cs.width : zs.width, h = o.color ? cs.height : zs.height;
    if (o.color && zuse) w = w < zs.width ? w : zs.width, h = h < zs.height ? h : zs.height;
    constexpr uint32_t lim = kMxMaxCoord + 1;
    if (w > lim || h > lim) note(dev, "target larger than the rasterizer"), w = w < lim ? w : lim, h = h < lim ? h : lim;
    if (!clip_rect(st, w, h, o.clip)) return false;
    o.fb.w = w, o.fb.h = h;

    // depth and stencil in the local buffer
    const bool z24 = zuse && zs.fmt == PipeFmt::kZ24UnormS8Uint, dtest = zuse && st.ds.depth_test;
    const bool stencil = z24 && st.ds.stencil, dwrite = dtest && st.ds.depth_write;
    const pipe::Stencil& sf = st.ds.front;
    const bool swrite = stencil && sf.writemask &&
                        (sf.fail != PipeStencilOp::kKeep || sf.zfail != PipeStencilOp::kKeep || sf.zpass != PipeStencilOp::kKeep);
    o.depth = dtest, o.zmax = z24 ? 16777215.0 : 65535.0;
    o.depth_mode = dtest ? kDepthEnable | (dwrite ? kDepthWrite : 0u) | static_cast<uint32_t>(st.ds.depth_func) << kDepthFuncShift : 0u;
    if (zuse) {
        uint32_t pp = 0;
        (void)mx_pp(o.lb.pitch, pp);
        o.lb_format = lb_format(zs.fmt);
        o.lb_read = pp | kLbReadDst | (dual(d) ? kLbScanline2 : 0u);
        o.lb_write = dwrite || swrite ? kLbWriteEnable : 0u;
    }
    if (stencil) {
        const pipe::Stencil& sb = st.ds.back;
        if (sb.func != sf.func || sb.fail != sf.fail || sb.zfail != sf.zfail || sb.zpass != sf.zpass || sb.ref != sf.ref ||
            sb.mask != sf.mask || sb.writemask != sf.writemask)
            note(dev, "two-sided stencil");
        o.stencil_mode = kStencilEnable | kStencilWidth8 | stencil_op(dev, sf.zpass) << kStencilPassShift |
                         stencil_op(dev, sf.zfail) << kStencilZFailShift | stencil_op(dev, sf.fail) << kStencilFailShift |
                         static_cast<uint32_t>(sf.func) << kStencilFuncShift;
        o.stencil_data = uint32_t{sf.ref} | uint32_t{sf.mask} << 8 | uint32_t{sf.writemask} << 16;
    } else if (z24 && dwrite) { // depth writes keep the stencil byte
        o.stencil_mode = kStencilEnable | kStencilWidth8 | static_cast<uint32_t>(PipeCompare::kAlways) << kStencilFuncShift;
        o.stencil_data = 0xffu << 8;
    }

    // colour
    const pipe::Blend& bl = st.blend[0];
    if (o.color) {
        uint32_t pp = 0;
        (void)mx_pp(o.fb.pitch, pp);
        o.fb_mask = plane_mask(cs.fmt, bl.color_mask);
        if (bl.logic && bl.logic_op != abi::PipeLogicOp::kCopy) o.logic = kLogicOpEnable | static_cast<uint32_t>(bl.logic_op) << 1;
        else o.blend = blend_mode(dev, bl);
        o.fb_read = pp | (o.blend || o.logic ? kFbReadDst : 0u) | (dual(d) ? kFbScanline2 : 0u);
        o.fb_write = o.fb_mask ? 1u : 0u;
        o.dither = kDitherUnit | kDitherRgb;
    }

    // one texture unit
    for (uint32_t n = tnl::tex_units(st); n; n &= n - 1) {
        const auto u = static_cast<uint32_t>(__builtin_ctz(n));
        if (!tex_hw(d)) {
            note(dev, "textures on this rasterizer");
            break;
        }
        if (o.tex) {
            note(dev, "more textures than units");
            break;
        }
        if (texture(d, st, u, o.t)) o.tex = true;
        else note(dev, "texture outside the local buffer or of this format");
    }
    const pipe::Fixed& ff = *st.ff;
    if (pipe::color_sum(ff) && o.tex) note(dev, "colour sum");
    if (ff.alpha_func != PipeCompare::kAlways)
        o.alpha_test = kAlphaTestEnable | static_cast<uint32_t>(ff.alpha_func) << kAlphaFuncShift | unorm8(ff.alpha_ref) << kAlphaRefShift;

    // fog, Delta unit and render command
    o.fog = ff.fog != abi::PipeFog::kOff;
    o.fog_color = pack_constant(ff.fog_color) & 0xffffffu;
    o.delta = (is_300sx(d) ? 0u : kDeltaTargetMx) | (z24 ? kDeltaDepth24 : kDeltaDepth16) | (o.depth ? kDeltaDepth : 0u) | kDeltaSmooth |
              kDeltaSubPixel | kDeltaDiamondExit | kDeltaClamp | (o.tex ? kDeltaTexture : 0u) | (o.fog ? kDeltaFog : 0u);
    o.render = kRenderTrapezoid | kRenderSubPixel | (o.tex ? kRenderTexture : 0u) | (o.fog ? kRenderFog : 0u);
    if (b.fill && (st.rs.flags & abi::kPipeRsPolyStipple)) note(dev, "polygon stipple");
    return true;
}

bool prepare(GlDev* d, const pipe::State& st, const tnl::Batch& b, bool& failed) {
    if (&st == d->prep_st && st.gen_render && st.gen_render == d->prep_gen && b.fill == d->prep_fill) {
        failed = d->prep_failed;
        return d->prep_ok;
    }
    const bool ok = prepare_uncached(d, st, b, d->prep, failed);
    d->prep_st = &st, d->prep_gen = st.gen_render, d->prep_fill = b.fill, d->prep_ok = ok, d->prep_failed = failed;
    d->engine_dirty = true;
    return ok;
}

// --- emission ---

constexpr uint32_t kStateWords = 2 * (52 + kTxBaseAddrs);

void emit_state(GlDev* d, const Draw& o) {
    if (!room(d, kStateWords)) return;
    const pipe::Rect& c = o.clip;
    reg(d, kWaitForCompletion, 0);
    reg(d, kRasterizerMode, (dual(d) ? kRmMultiGlint : 0u) | (host_setup(d) ? kRmBiasNearlyHalf : 0u));
    if (!is_300sx(d)) reg(d, kPixelSize, 0);
    reg(d, kScreenSize, o.fb.h << 16 | o.fb.w);
    reg(d, kScissorMinXY, c.y << 16 | c.x), reg(d, kScissorMaxXY, (c.y + c.h) << 16 | (c.x + c.w));
    reg(d, kScissorMode, kScissorUser | kScissorScreen);
    reg(d, kWindowOrigin, 0);
    reg(d, kFbWindowBase, o.fb.base), reg(d, kFbReadMode, o.fb_read), reg(d, kFbWriteMode, o.fb_write);
    reg(d, kFbHardwareWriteMask, o.fb_mask), reg(d, kFbSoftwareWriteMask, ~0u), reg(d, kFbPixelOffset, 0);
    reg(d, kLbWindowBase, o.lb.base), reg(d, kLbReadMode, o.lb_read), reg(d, kLbReadFormat, o.lb_format);
    reg(d, kLbWriteFormat, o.lb_format), reg(d, kLbWriteMode, o.lb_write), reg(d, kLbSourceOffset, 0);
    reg(d, kWindow, 0), reg(d, kDepthMode, o.depth_mode), reg(d, kStencilMode, o.stencil_mode);
    reg(d, kStencilData, o.stencil_data), reg(d, kAlphaTestMode, o.alpha_test);
    reg(d, kAlphaBlendMode, o.blend), reg(d, kDitherMode, o.dither), reg(d, kLogicalOpMode, o.logic);
    reg(d, kColorDdaMode, kCddaEnable | kCddaGouraud), reg(d, kFogMode, o.fog ? kFogEnable : 0u), reg(d, kFogColor, o.fog_color);
    reg(d, kAreaStippleMode, 0), reg(d, kAntialiasMode, 0), reg(d, kRouterMode, 0);
    const TexUnit& t = o.t;
    reg(d, kTextureAddressMode, o.tex ? t.tam : 0u), reg(d, kTextureReadMode, o.tex ? t.trm : 0u);
    reg(d, kTextureColorMode, o.tex ? t.tcm : 0u);
    if (!tex_hw(d)) {
        if (!host_setup(d)) reg(d, kDeltaMode, o.delta);
        return;
    }
    reg(d, kTextureFormat, kTexFormatRgba);
    reg(d, kTextureFilterMode, o.tex ? kTfmEnable : 0u), reg(d, kBorderColor, 0), reg(d, kTextureEnvColor, t.env_color);
    reg(d, kTextureCacheControl, kTccEnable | kTccInvalidate);
    for (uint32_t l = 0; l < kTxBaseAddrs; ++l) reg(d, kTxBaseAddr0 + l, t.addr[l < kMaxLevels ? l : kMaxLevels - 1]);
    if (!host_setup(d)) reg(d, kDeltaMode, o.delta);
}

// R, G, B, A, F, X, Y, Z, then S, T, Q of the unit
uint32_t vertex_words(const Draw& o, const tnl::Batch& b, uint32_t i, uint32_t* w, bool sum) {
    constexpr float k255 = 1.0f / 255.0f;
    const tnl::Vertex& v = b.vertex(i);
    const uint32_t col = sum ? tnl::color_with_spec(v) : v.argb;
    uint32_t n = 0;
    w[n++] = fm::bits(static_cast<float>(col >> 16 & 255) * k255), w[n++] = fm::bits(static_cast<float>(col >> 8 & 255) * k255);
    w[n++] = fm::bits(static_cast<float>(col & 255) * k255), w[n++] = fm::bits(static_cast<float>(col >> 24) * k255);
    w[n++] = fm::bits(o.fog ? static_cast<float>(v.spec >> 24) * k255 : 1.0f);
    w[n++] = fm::bits(v.x), w[n++] = fm::bits(v.y), w[n++] = fm::bits(fm::clamp(v.z, 0.0f, 1.0f));
    if (o.tex) {
        const float* t = b.tex(i, o.t.unit);
        w[n++] = fm::bits(t[0] * v.rhw), w[n++] = fm::bits(o.t.one_d ? 0.0f : t[1] * v.rhw), w[n++] = fm::bits(t[3] * v.rhw);
    }
    return n;
}

constexpr uint32_t kTriWords = kDeltaTriWords > 2 * kSetupMaxRegs ? kDeltaTriWords : 2 * kSetupMaxRegs;

// The rasterizer's registers of a triangle from the Delta's vertex words
void host_triangle(GlDev* d, const Draw& o, const uint32_t (*w)[kDeltaMaxWords]) {
    SetupVtx v[3];
    for (uint32_t k = 0; k < 3; ++k) {
        auto f = [&](uint32_t i) { return fm::from_bits(w[k][i]); };
        v[k] = SetupVtx{f(5), f(6), f(7), {f(0), f(1), f(2), f(3)}, f(4)};
    }
    TriSetup s;
    if (!setup_triangle(v, o.zmax, s)) return;
    const uint32_t what = kSetupColor | (o.depth ? kSetupDepth : 0u) | (o.fog ? kSetupFog : 0u);
    setup_regs(s, what, o.render, [d](uint32_t tag, uint32_t x) { reg(d, tag, x); });
}

void triangle(GlDev* d, const Draw& o, const tnl::Batch& b, uint32_t i, bool sum) {
    // the secondary colour added at the vertices: exact unless a sum saturates there
    for (uint32_t k = 0; sum && k < 3; ++k) {
        const tnl::Vertex& v = b.vertex(i + k);
        for (uint32_t sh = 0; sh < 24; sh += 8)
            if ((v.argb >> sh & 255) + (v.spec >> sh & 255) > 255) {
                note(&d->base, "saturated colour sum");
                k = 3;
                break;
            }
    }
    if (!room(d, kTriWords)) return;
    uint32_t w[3][kDeltaMaxWords], n[3];
    for (uint32_t k = 0; k < 3; ++k) n[k] = vertex_words(o, b, i + k, w[k], sum);
    if (host_setup(d)) host_triangle(d, o, w);
    else delta_triangle(d->ring, d->stores, w, n, o.render);
    ++d->tris;
}

bool gl_draw_tris(FbDev* self, const pipe::State& st, const tnl::Batch& b) {
    GlDev* d = dev_of(self);
    bool failed = false;
    if (self->hw_lost) return false;
    if (!prepare(d, st, b, failed)) return !failed;
    const Draw& o = d->prep;
    if (d->engine_dirty) {
        emit_state(d, o);
        d->engine_dirty = false, d->engine_3d = true;
        d->stores.forget();
    }
    const bool sum = pipe::color_sum(*st.ff) && !o.tex;
    for (uint32_t i = 0; i + 3 <= b.verts; i += 3) triangle(d, o, b, i, sum);
    ++d->draws;
    (void)ring_kick(d->ring);
    return !self->hw_lost;
}

// --- colour buffers, copies ---

// Rows of a partial product width; with two MX rows of the interleaved aperture, the buffer at an even scanline
bool gl_color_layout(FbDev* self, ColorSurf& s) {
    const GlDev* d = dev_of(self);
    const uint32_t cpp = pipe::fmt_info(s.fmt).bytes, p = eng_pitch(d, s.width);
    if (!(s.use & (abi::kTexUseTarget | abi::kTexUseScanout)) || (cpp != 1 && cpp != 2 && cpp != 4) || !p || s.height > kMxMaxCoord + 1)
        return false;
    s.tiling = kEngineRows, s.shows = false;
    if (dual(d)) s.pitch = d->stride, s.align = 2 * d->stride, s.bytes = uint64_t{d->stride} * ((s.height + 1) & ~1u);
    else s.pitch = p * cpp, s.align = 4096, s.bytes = uint64_t{s.pitch} * s.height;
    return true;
}
bool gl_color_show(FbDev*, const ColorSurf&, bool) { return false; }
bool gl_color_cpu_begin(FbDev* self, const ColorSurf& s, const pipe::Rect& r, bool, CpuRows& out) {
    GlDev* d = dev_of(self);
    gl_wait_idle(self);
    out.pitch = s.pitch, out.at = const_cast<uint8_t*>(d->vram) + s.vram_off + uint64_t{r.y} * s.pitch + r.x * pipe::fmt_info(s.fmt).bytes;
    return true;
}
void gl_color_cpu_end(FbDev*, const ColorSurf&, const pipe::Rect&, bool) { glint::mb(); }
bool gl_color_2d(FbDev* self, const ColorOp& op) {
    GlDev* d = dev_of(self);
    const ColorSurf& ds = *op.dst;
    Target t;
    if (op.kind == ColorOpKind::kFill) {
        if (!fb_target(d, ds.vram_off, ds.pitch, op.bytes, op.x + op.w, op.y + op.h, t) || !fill(d, t, pipe::Rect{op.x, op.y, op.w, op.h}, op.pixel, ~0u))
            return false;
        (void)ring_kick(d->ring);
        return true;
    }
    if (op.kind != ColorOpKind::kCopy || !op.src) return false;
    return self->hw_copy_area(self, Area{ds.vram_off, ds.pitch, op.x, op.y}, Area{op.src->vram_off, op.src->pitch, op.sx, op.sy}, op.w, op.h, op.bytes);
}

// Copies of the same size between colour buffers; textures live in the local buffer, so nothing is scaled
bool gl_blit(FbDev* self, const pipe::Surface& ds, const pipe::Rect& dr, const pipe::Surface& ss, const pipe::Rect& sr, abi::PipeFilter,
             bool mirror_x, bool mirror_y) {
    if (ds.driver_zs || ss.driver_zs) return pipe_decline(*self, "blit: local buffer");
    if (mirror_x || mirror_y || ds.fmt != ss.fmt || dr.w != sr.w || dr.h != sr.h) return pipe_decline(*self, "blit: scaled, mirrored or converted");
    const uint32_t cpp = pipe::fmt_info(ds.fmt).bytes;
    if (!self->hw_copy_area(self, Area{ds.mem.vram, ds.pitch, dr.x, dr.y}, Area{ss.mem.vram, ss.pitch, sr.x, sr.y}, sr.w, sr.h, cpp))
        return pipe_decline(*self, "blit: layout", ds.width);
    return true;
}

void gl_caps(FbDev* self, abi::PipeCaps& c) {
    const bool tex = tex_hw(dev_of(self));
    c.level = static_cast<uint32_t>(abi::PipeLevel::kFixed), c.features = abi::kPipeFeatHw;
    c.max_tex_size = tex ? kMaxTex : 0, c.max_fs_units = tex ? 1 : 0, c.max_targets = 1, c.max_attribs = pipe::kMaxAttribs;
    c.max_point_size = c.max_line_width = fm::bits(64.0f);
    c.env_ops = tex ? bit(PipeEnvOp::kReplace) | bit(PipeEnvOp::kModulate) | bit(PipeEnvOp::kInterpolate) : 0u;
    using F = PipeBlendFactor;
    c.blend_src = bit(F::kZero) | bit(F::kOne) | bit(F::kDstColor) | bit(F::kOneMinusDstColor) | bit(F::kSrcAlpha) |
                  bit(F::kOneMinusSrcAlpha) | bit(F::kDstAlpha) | bit(F::kOneMinusDstAlpha) | bit(F::kSrcAlphaSaturate);
    c.blend_dst = bit(F::kZero) | bit(F::kOne) | bit(F::kSrcColor) | bit(F::kOneMinusSrcColor) | bit(F::kSrcAlpha) |
                  bit(F::kOneMinusSrcAlpha) | bit(F::kDstAlpha) | bit(F::kOneMinusDstAlpha);
    c.blend_eqs = bit(PipeBlendEq::kAdd);
    c.stencil_ops = 0xffu & ~(bit(PipeStencilOp::kIncrWrap) | bit(PipeStencilOp::kDecrWrap));
    c.tex_wraps = tex ? bit(PipeWrap::kRepeat) | bit(PipeWrap::kMirroredRepeat) | bit(PipeWrap::kClampToEdge) : 0u;
    c.fixed_flags = abi::kPipeFixedLogicOp | abi::kPipeFixedColorMask;
    c.target_align = 4;
}

uint32_t gl_fmt_caps(FbDev* self, PipeFmt f) {
    const GlDev* d = dev_of(self);
    uint32_t c = pipe::fmt_is_vertex(f) ? abi::kFmtCapVertex : 0u; // the CPU reads vertices
    if (tex_hw(d) && tex_fmt(f)) c |= abi::kFmtCapFilter;
    if (color_fmt(f)) c |= abi::kFmtCapRender | abi::kFmtCapBlend;
    return depth_fmt(d, f) ? c | abi::kFmtCapRender : c;
}

} // namespace

void gl_init_pipe(FbDev& b) {
    GlDev* d = dev_of(&b);
    // the local buffer of the MX holds depth, stencil and textures: GPU-only memory behind the frame buffer
    if (d->lb_bytes) {
        b.high_start = b.vram_bytes, b.high_end = b.vram_bytes + d->lb_bytes;
        b.high_write = gl_high_write, b.high_read = gl_high_read, b.zs_high = true;
    }
    b.hw_3d_accel = true, b.hw_stencil = b.hw_depth24 = d->lb_bytes && d->lb_z24;
    // Delta unit and rasterizer x, y: 16.16 fixed point
    b.tnl_coord_min = -kDeltaCoord, b.tnl_coord_max = kDeltaCoord;
    b.pipe_caps = gl_caps, b.pipe_fmt_caps = gl_fmt_caps, b.pipe_zs_size = gl_zs_size;
    if (tex_hw(d)) b.pipe_tex_size = gl_tex_size, b.pipe_tex_write = gl_tex_write, b.pipe_tex_read = gl_tex_read;
    b.pipe_clear = gl_clear, b.draw_tris = gl_draw_tris, b.pipe_blit = gl_blit;
    b.color_layout = gl_color_layout, b.color_show = gl_color_show, b.color_cpu_begin = gl_color_cpu_begin;
    b.color_cpu_end = gl_color_cpu_end, b.color_2d = gl_color_2d;
}

} // namespace fb::gl
