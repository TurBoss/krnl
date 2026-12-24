// intel-i740: AGP memory, batches, fixed-function triangles of the shared T&L layer, clears, textures and blits
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Instructions, state values and texture tiles as Intel's Win9x Direct3D HAL sends them (i740_3d_regs.h): batches in AGP
// memory started through the FIFO and ended by a store of their number into a status page, textures in AGP memory only
// (SDM 2.2.5), colour and depth buffers in local memory, depth tiled through a fence as the HAL does.

#include "drivers/intel-i740/i740.h"

namespace fb::i740 {

namespace fm = gpu::fmath;
using namespace fb::fixed;
using abi::PipeTexTarget;

gpu::RangeHeap g_gart; // GART pages from kSysOff

namespace {

// --- Memory ---

const SysMem* sys_at(const I740Dev* d, uint64_t off) {
    for (const SysMem& s : d->sys)
        if (off >= s.off && off - s.off < s.size) return &s;
    return nullptr;
}

// The CPU's view of [off, off + bytes): local memory or one block of system pages
uint8_t* cpu_at(const I740Dev* d, uint64_t off, uint64_t bytes) {
    if (!bytes) bytes = 1;
    if (off + bytes <= d->vram) return reinterpret_cast<uint8_t*>(const_cast<uint32_t*>(d->base.pixels)) + off;
    const SysMem* s = sys_at(d, off);
    return s && off + bytes <= s->off + s->size ? s->cpu + (off - s->off) : nullptr;
}
bool in_vram(const I740Dev* d, uint64_t off, uint64_t bytes) { return off + bytes <= d->vram; }
bool in_sys(const I740Dev* d, uint64_t off, uint64_t bytes) { return off >= kSysOff && cpu_at(d, off, bytes); }
// Address on the card: local memory from 0, system pages through the aperture
uint32_t card_at(const I740Dev* d, uint64_t off) { return static_cast<uint32_t>(off < kSysOff ? off : d->aper_bus + (off - kSysOff)); }

bool sys_take(FbDev* self, uint64_t bytes, uint64_t& off, uint8_t*& cpu) {
    I740Dev* d = dev_of(self);
    const uint64_t size = (bytes + kPage - 1u) & ~uint64_t{kPage - 1u};
    if (!d->agp_on || !size || size > self->sys_limit || self->sys_used > self->sys_limit - size) return false;
    const uint64_t at = g_gart.alloc(size, kPage);
    gpu::Vec<uint64_t> bus;
    uint32_t handle = 0;
    uint8_t* p = at && bus.resize(size / kPage) ? sys_pages(d->ring, static_cast<uint32_t>(size / kPage), bus.data(), handle) : nullptr;
    const bool bound = p && gart_bind(d->ring, d->agp, static_cast<uint32_t>((at - kSysOff) / kPage), handle, static_cast<uint32_t>(size / kPage));
    size_t pos = 0;
    while (pos < d->sys.size() && d->sys[pos].off < at) ++pos;
    if (!bound || !d->sys.push({})) {
        if (bound) gart_unbind(d->ring, d->agp, static_cast<uint32_t>((at - kSysOff) / kPage), static_cast<uint32_t>(size / kPage));
        if (p) sys_free(d->ring, handle);
        if (at) g_gart.release(at, size);
        return false;
    }
    for (size_t i = d->sys.size() - 1u; i > pos; --i) d->sys[i] = d->sys[i - 1u];
    d->sys[pos] = {at, size, p, handle};
    self->sys_used += size;
    off = at, cpu = p;
    return true;
}

void sys_give(FbDev* self, uint64_t off) {
    I740Dev* d = dev_of(self);
    for (size_t i = 0; i < d->sys.size(); ++i) {
        if (d->sys[i].off != off) continue;
        const SysMem s = d->sys[i];
        gart_unbind(d->ring, d->agp, static_cast<uint32_t>((s.off - kSysOff) / kPage), static_cast<uint32_t>(s.size / kPage));
        sys_free(d->ring, s.handle);
        g_gart.release(s.off, s.size);
        self->sys_used -= s.size;
        for (; i + 1u < d->sys.size(); ++i) d->sys[i] = d->sys[i + 1u];
        d->sys.pop();
        return;
    }
}

uint8_t* sys_cpu(const FbDev* self, uint64_t off, uint64_t bytes) { return cpu_at(reinterpret_cast<const I740Dev*>(self), off, bytes); }

// --- Batches ---

uint32_t status_seq(const I740Dev* d) { return *reinterpret_cast<volatile const uint32_t*>(d->cmd + kStatusSeq); }
uint32_t* batch_words(I740Dev* d) { return reinterpret_cast<uint32_t*>(d->cmd + size_t{d->batch} * kBatchBytes); }
constexpr uint32_t kBatchDwords = kBatchBytes / 4u, kTail = 4; // store and padding

// Room for n more dwords in the batch, behind the work of its previous use
bool room(I740Dev* d, uint32_t n) {
    if (d->dead || !d->agp_on) return false;
    if (d->pos + n + kTail > kBatchDwords) submit(d);
    return n + kTail <= kBatchDwords && (d->pos || wait_seq(d, d->batch_seq[d->batch]));
}
void put(I740Dev* d, uint32_t v) { batch_words(d)[d->pos++] = v; }

// --- Surfaces ---

struct Dest {
    uint32_t off = 0, pitch = 0;
};

// A target of the 3D engine: RGB565 or Z16 in local memory, untiled rows or rows behind a fence
bool target_of(const I740Dev* d, const pipe::Surface& s, Dest& t) {
    const FbDev* dev = &d->base;
    t.off = static_cast<uint32_t>(s.mem.vram), t.pitch = s.driver_zs ? zs_pitch(s.width) : s.pitch;
    if (!t.pitch || s.samples != 1 || s.layers != 1 || (t.off & 7u) || (t.pitch & 7u) || t.pitch > kColorMaxPitch)
        return pipe_decline(*dev, "target layout", s.width);
    if (s.width > kTargetMaxW || s.height > kTargetMaxH || s.width * 2u > t.pitch || !in_vram(d, t.off, uint64_t{t.pitch} * s.height))
        return pipe_decline(*dev, "target outside local memory", s.width);
    return true;
}

int32_t fence_of(const I740Dev* d, uint32_t start) {
    for (uint32_t i = 0; i < kFences; ++i)
        if (d->fence[i].pitch && d->fence[i].start == start) return static_cast<int32_t>(i);
    return -1;
}

// The first use of a depth buffer tiles it through a free fence, for its whole life (pitch, start, end as the HAL writes)
void tile_depth(I740Dev* d, uint64_t at, uint32_t width, uint32_t height) {
    const uint32_t start = static_cast<uint32_t>(at), pitch = zs_pitch(width);
    if (fence_of(d, start) >= 0 || (start % kFenceGrain) || pitch > kFencePitchMax) return;
    for (uint32_t i = 0; i < kFences; ++i) {
        Fence& f = d->fence[i];
        if (f.pitch) continue;
        f = {start, start + static_cast<uint32_t>(zs_bytes(width, height)), pitch};
        submit(d), hw_wait_idle(&d->base);
        const uint32_t reg = kRegFence + 4u * i, p = fence_word(0, 0, pitch);
        w32(d->mmio, reg, p), w32(d->mmio, reg, p | fence_word(start, 0, 0)), w32(d->mmio, reg, fence_word(start, f.end, pitch));
        return;
    }
}

// --- State ---

constexpr uint32_t kCtxMax = 160;
struct Ctx {
    uint32_t w[kCtxMax];
    uint32_t n = 0;
    void put(uint32_t v) {
        if (n < kCtxMax) w[n++] = v;
    }
};

struct Draw {
    Ctx ctx;
    Dest color, depth;
    bool tex = false;
    uint32_t unit = 0;
    pipe::Rect clip; // the scissor within the targets
    uint32_t wd = 0, ht = 0;
};

// Source src with operand of unit `unit` is s with o; the previous colour of unit 0 is the primary one
bool env_is(uint32_t src, uint32_t operand, abi::PipeEnvSrc s, abi::PipeEnvOperand o, uint32_t unit) {
    const bool tex = s == abi::PipeEnvSrc::kTexture;
    const bool hit = src == static_cast<uint32_t>(s) || (tex && src == static_cast<uint32_t>(abi::PipeEnvSrc::kTexture0) + unit) ||
                     (s == abi::PipeEnvSrc::kPrevious && src == static_cast<uint32_t>(abi::PipeEnvSrc::kPrimary));
    return hit && operand == static_cast<uint32_t>(o);
}

bool tex_alpha(PipeFmt f) { return f != PipeFmt::kB5G6R5Unorm; }

// The HAL's texture blend modes (D3D DECAL, MODULATE, DECALALPHA, MODULATEALPHA) for the unit's environment
uint32_t tex_blend(const FbDev* dev, const abi::PipeTexEnv& e, uint32_t unit, bool alpha) {
    using O = abi::PipeEnvOperand;
    using S = abi::PipeEnvSrc;
    using Op = abi::PipeEnvOp;
    auto op = [](uint32_t v, Op o) { return v == static_cast<uint32_t>(o); };
    auto pair = [&](const uint32_t* src, const uint32_t* operand, O o) {
        return (env_is(src[0], operand[0], S::kTexture, o, unit) && env_is(src[1], operand[1], S::kPrevious, o, unit)) ||
               (env_is(src[1], operand[1], S::kTexture, o, unit) && env_is(src[0], operand[0], S::kPrevious, o, unit));
    };
    const bool c_tex = op(e.op_rgb, Op::kReplace) && env_is(e.src_rgb[0], e.operand_rgb[0], S::kTexture, O::kColor, unit);
    const bool c_mod = op(e.op_rgb, Op::kModulate) && pair(e.src_rgb, e.operand_rgb, O::kColor);
    const bool c_decal = op(e.op_rgb, Op::kInterpolate) && env_is(e.src_rgb[0], e.operand_rgb[0], S::kTexture, O::kColor, unit) &&
                         env_is(e.src_rgb[1], e.operand_rgb[1], S::kPrevious, O::kColor, unit) &&
                         env_is(e.src_rgb[2], e.operand_rgb[2], S::kTexture, O::kAlpha, unit);
    const bool a_tex = op(e.op_a, Op::kReplace) && env_is(e.src_a[0], e.operand_a[0], S::kTexture, O::kAlpha, unit);
    const bool a_frag = op(e.op_a, Op::kReplace) && env_is(e.src_a[0], e.operand_a[0], S::kPrevious, O::kAlpha, unit);
    const bool a_mod = op(e.op_a, Op::kModulate) && pair(e.src_a, e.operand_a, O::kAlpha);
    if (!e.shift_rgb && !e.shift_a) {
        if (c_tex && a_tex) return kTexBlendDecal;
        if ((c_tex || c_decal) && a_frag && !alpha) return kTexBlendDecalAlpha; // texel alpha one: the texel's colour
        if (c_decal && a_frag) return kTexBlendDecalAlpha;
        if (c_mod && (a_mod || (a_frag && !alpha))) return kTexBlendModulateAlpha;
        if (c_mod && a_tex && alpha) return kTexBlendModulate;
    }
    note(dev, "texture environment");
    return kTexBlendModulateAlpha;
}

uint32_t wrap_code(const FbDev* dev, const pipe::Sampler& s, uint32_t axis, bool one_d) {
    const abi::PipeWrap w = one_d && axis ? abi::PipeWrap::kRepeat : s.wrap[axis];
    switch (w) {
    case abi::PipeWrap::kRepeat: return kWrapRepeat;
    case abi::PipeWrap::kMirroredRepeat: return kWrapMirror;
    case abi::PipeWrap::kClampToEdge: return kWrapClamp;
    case abi::PipeWrap::kClamp:
        if (s.mag == abi::PipeFilter::kLinear || tnl::min_filter(s) == abi::PipeFilter::kLinear) note(dev, "GL_CLAMP with linear filtering");
        return kWrapClamp;
    default: note(dev, "texture wrap mode without a border"); return kWrapClamp;
    }
}

uint32_t blend_code(const FbDev* dev, abi::PipeBlendFactor f, bool dst) {
    using F = abi::PipeBlendFactor;
    switch (f) {
    case F::kZero: return kBlendZero;
    case F::kOne: return kBlendOne;
    case F::kSrcColor: return kBlendSrcColor;
    case F::kOneMinusSrcColor: return kBlendInvSrcColor;
    case F::kSrcAlpha: return kBlendSrcAlpha;
    case F::kOneMinusSrcAlpha: return kBlendInvSrcAlpha;
    case F::kDstAlpha: return kBlendOne; // RGB565 targets: destination alpha one
    case F::kOneMinusDstAlpha: return kBlendZero;
    case F::kDstColor: return kBlendDstColor;
    case F::kOneMinusDstColor: return kBlendInvDstColor;
    case F::kSrcAlphaSaturate: // min(As, 1 - Ad) with Ad one
        if (!dst) return kBlendZero;
        break;
    default: break;
    }
    note(dev, "blend factor");
    return dst ? kBlendZero : kBlendOne;
}

uint32_t compare_code(abi::PipeCompare c) { return static_cast<uint32_t>(c) + 1u; } // never 1 .. always 8

bool swizzle_ok(const pipe::Texture& t) {
    const uint8_t* s = t.swizzle;
    const bool a = s[3] == abi::kPipeSwzA || (t.fmt == PipeFmt::kB5G6R5Unorm && s[3] == abi::kPipeSwz1);
    return s[0] == abi::kPipeSwzR && s[1] == abi::kPipeSwzG && s[2] == abi::kPipeSwzB && a;
}

// Levels the map gives the card: from the base level, down to the maximum level and the LOD clamp
void level_range(const pipe::TexBinding& b, uint32_t& first, uint32_t& last) {
    const pipe::Texture& t = b.tex;
    const pipe::Sampler& s = b.samp;
    const uint32_t top = t.levels - 1u, end = t.max_level < top ? t.max_level : top;
    first = last = t.base_level < end ? t.base_level : end;
    if (s.mip == abi::PipeMipFilter::kNone || first == end) return;
    last = t.base_level + static_cast<uint32_t>(fm::ifloor(fm::clamp(s.max_lod, 0.0f, 16.0f) + 0.5f));
    last = last < end ? last : end;
}

bool texture_ok(const I740Dev* d, const pipe::Texture& t) {
    return (t.target == PipeTexTarget::k2D || t.target == PipeTexTarget::k1D) && t.depth == 1 && t.samples == 1 && !t.stencil &&
           map_format(t.fmt) && t.driver_layout && pow2(t.width) && pow2(t.height) && t.width <= 1u << kMapMaxLog2 &&
           t.height <= 1u << kMapMaxLog2 && t.levels <= kMapMaxLevels && in_sys(d, t.mem.vram, t.mem.size);
}

// The 32 rows of the polygon stipple as the target's rows meet them, bit 31 the left pixel
void stipple_rows(const pipe::State& st, uint32_t height, uint32_t* rows) {
    const pipe::CoordRows cr = pipe::coord_rows(st.rs.flags, st.rs.coord_row, height);
    for (uint32_t y = 0; y < 32; ++y)
        rows[y] = st.rs.poly_stipple[static_cast<uint32_t>(fm::ifloor(cr.scale * (static_cast<float>(y) + 0.5f) + cr.offset)) & 31u];
}

// False: nothing to draw, with failed set nothing the hardware can do. With query the hardware stays untouched.
bool prepare(I740Dev* d, const pipe::State& st, bool fill, Draw& w, bool& failed, bool query) {
    const FbDev* dev = &d->base;
    const pipe::Surface &zs = st.zs, none{}, &color = st.ncolor ? st.color[0] : none;
    failed = true;
    if (!color.valid()) return pipe_decline(*dev, "draw: no colour target");
    if (color.fmt != PipeFmt::kB5G6R5Unorm) return pipe_decline(*dev, "draw: colour format", static_cast<uint32_t>(color.fmt));
    if (zs.valid() && zs.fmt != PipeFmt::kZ16Unorm) return pipe_decline(*dev, "draw: depth format", static_cast<uint32_t>(zs.fmt));
    if (!target_of(d, color, w.color) || (zs.valid() && !target_of(d, zs, w.depth))) return false;
    w.wd = color.width, w.ht = color.height;
    if (zs.valid()) w.wd = w.wd < zs.width ? w.wd : zs.width, w.ht = w.ht < zs.height ? w.ht : zs.height;
    if (!clip_rect(st, w.wd, w.ht, w.clip)) return failed = false;
    failed = false;
    if (zs.valid() && zs.driver_zs && !query) tile_depth(d, zs.mem.vram, zs.width, zs.height);
    const pipe::Fixed& ff = *st.ff;
    const pipe::Blend& bl = st.blend[0];
    Ctx& c = w.ctx;
    c.put(kCtlFlush);
    c.put(state(kOpColor, 1)), c.put(card_at(d, w.color.off)), c.put(color_info(w.color.pitch, w.wd, w.ht));
    const Dest& zb = zs.valid() ? w.depth : w.color;
    c.put(state(kOpDepth, 1)), c.put(card_at(d, zb.off)), c.put(zb.pitch / 8u);

    // Texture
    const uint32_t units = tnl::tex_units(st);
    uint32_t blend_mode = kTexBlendModulate, wrap_u = kWrapRepeat, wrap_v = kWrapRepeat, minf = kMinNearest, magf = kMagNearest;
    uint32_t lod_dither = kLodDitherDefault, bias = static_cast<uint16_t>(-static_cast<int32_t>(kLodBiasOffset));
    uint32_t map[4 + kMapMaxLevels], map_n = 0;
    for (uint32_t u = 0; u < abi::kPipeFixedUnits; ++u) {
        if (!(units >> u & 1u)) continue;
        if (w.tex) {
            note(dev, "a second texture unit");
            break;
        }
        const pipe::TexBinding& b = st.tex[1][u];
        const pipe::Texture& t = b.tex;
        if (!texture_ok(d, t)) {
            note(dev, in_vram(d, t.mem.vram, t.mem.size) ? "texture in local memory" : "texture of this size, format or target");
            continue;
        }
        if (!swizzle_ok(t)) note(dev, "texture swizzle");
        w.tex = true, w.unit = u;
        const pipe::Sampler& s = b.samp;
        blend_mode = tex_blend(dev, ff.unit[u].env, u, tex_alpha(t.fmt));
        const bool one_d = t.target == PipeTexTarget::k1D;
        wrap_u = wrap_code(dev, s, 0, one_d), wrap_v = wrap_code(dev, s, 1, one_d);
        uint32_t first = 0, last = 0;
        level_range(b, first, last);
        const uint32_t lw = mip_dim(t.width, first), lh = mip_dim(t.height, first), n = last - first + 1u;
        const bool lin_min = tnl::min_filter(s) == abi::PipeFilter::kLinear;
        magf = s.mag == abi::PipeFilter::kLinear ? kMagLinear : kMagNearest;
        if (n == 1u) {
            minf = lin_min ? kMinLinear : kMinNearest;
        } else { // the HAL's LINEARMIPNEAREST and LINEARMIPLINEAR: the nearest-texel modes with the LOD dither weight 0
            minf = s.mip == abi::PipeMipFilter::kLinear ? kMinMipLinear : kMinMipNearest;
            if (lin_min) lod_dither = 0;
        }
        if (s.min_lod > 0.0f && n > 1u) note(dev, "minimum level of detail");
        const int32_t hb = fm::iround(fm::clamp(s.lod_bias, -2047.0f, 2047.0f) * static_cast<float>(kLodBiasOne)) - static_cast<int32_t>(kLodBiasOffset);
        if (hb < -32768 || hb > 32767) note(dev, "texture LOD bias");
        bias = static_cast<uint32_t>(hb < -32768 ? -32768 : hb > 32767 ? 32767 : hb) & 0xffffu;
        map[map_n++] = state(kOpMap, n + 2u), map[map_n++] = n;
        map[map_n++] = log2_floor(tile_rows(lh, 16)) << kMapTileShift | kMapBase | map_format(t.fmt);
        map[map_n++] = log2_floor(lh) << 16 | log2_floor(lw);
        for (uint32_t l = first; l <= last; ++l) map[map_n++] = card_at(d, t.mem.vram + tex_level_off(t, l));
    }

    // Fragments
    const bool ztest = zs.valid() && st.ds.depth_test, zwrite = ztest && st.ds.depth_write;
    bool blend = bl.enable;
    uint32_t src = blend ? blend_code(dev, bl.src_rgb, false) : kBlendOne, dst = blend ? blend_code(dev, bl.dst_rgb, true) : kBlendZero;
    if (blend && bl.eq_rgb != abi::PipeBlendEq::kAdd) note(dev, "blend equation");
    if (bl.logic && bl.logic_op != abi::PipeLogicOp::kCopy) note(dev, "logic operation");
    const uint32_t cmask = bl.color_mask & 7u;
    if (!cmask) blend = true, src = kBlendZero, dst = kBlendOne; // the target keeps its colour
    else if (cmask != 7u) note(dev, "colour mask of some channels");
    const bool fog = ff.fog != abi::PipeFog::kOff, spec = pipe::color_sum(ff), atest = ff.alpha_func != abi::PipeCompare::kAlways;
    const uint32_t ref = unorm8(ff.alpha_ref);
    if (atest && ff.alpha_func != abi::PipeCompare::kNever && (ref & ~kAlphaRefMask)) note(dev, "alpha test reference of 5 bits");
    const bool stipple = fill && (st.rs.flags & abi::kPipeRsPolyStipple);
    const struct {
        uint32_t op, v;
    } words[] = {
        {kSDither, kDitherOff}, {kSEdgeAa, 0}, {kSMono, 0}, {kSZEnable, ztest ? kZOn : kZOff}, {kSZWrite, kZWriteKeep | (zwrite ? kZWriteOn : 0u)},
        {kSAlphaTest, atest}, {kSBlend, blend}, {kSFog, fog}, {kSSpecular, spec}, {kSStipple, stipple}, {kSLodDither, lod_dither},
        {kSUnk0b, 0}, {kSUnk0c, 0}, {kSTexture, w.tex}, {kSWrapU, wrap_u}, {kSWrapV, wrap_v}, {kSMinFilter, minf}, {kSMagFilter, magf},
        {kSTexBlend, blend_mode}, {kSLodBias, bias}, {kSUnk14, 0}, {kSSrcBlend, src}, {kSDstBlend, dst}, {kSCull, kCullNone},
        {kSZFunc, ztest ? compare_code(st.ds.depth_func) : kCmpAlways}, {kSAlphaRef, ref & kAlphaRefMask},
        {kSAlphaFunc, compare_code(ff.alpha_func)}, {kSFill, kFillSolid}, {kSShade, kShadeGouraud}, {kSZBias, 0},
        {kSAaMode, kAaModeDefault}, {kSUnk1f, 0}, {kSUnk20, kUnk20Default}, {kSUnk21, 0}, {kSColorKey, kKeyOff}, {kSUnk25, 0},
    };
    for (const auto& s : words) c.put(state(s.op, s.v));
    c.put(state(kOpFog, 0)), c.put(unorm8(ff.fog_color[0]) << 16 | unorm8(ff.fog_color[1]) << 8 | unorm8(ff.fog_color[2]));
    if (stipple) {
        uint32_t rows[32];
        stipple_rows(st, color.height, rows);
        for (uint32_t y = 0; y < 32; ++y) c.put(kOpStippleRow), c.put(y), c.put(rows[y]);
    }
    if (map_n) {
        c.put(kCtlFlush);
        for (uint32_t i = 0; i < map_n; ++i) c.put(map[i]);
    }
    return true;
}

// Emits the state the card does not hold, and again after new texels
bool load(I740Dev* d, const Draw& w) {
    const bool same = d->ctx_valid && d->ctx.size() == w.ctx.n && !__builtin_memcmp(d->ctx.data(), w.ctx.w, w.ctx.n * 4u);
    if (same && !d->tex_dirty) return true;
    if (!room(d, w.ctx.n)) return pipe_decline(d->base, "draw: no batch");
    for (uint32_t i = 0; i < w.ctx.n; ++i) put(d, w.ctx.w[i]);
    if (!d->ctx.resize(w.ctx.n)) return false;
    __builtin_memcpy(d->ctx.data(), w.ctx.w, w.ctx.n * 4u);
    d->ctx_valid = true, d->tex_dirty = false;
    return true;
}

// --- Triangles ---

// A vertex as the card takes it, with the texture coordinates times its 1/w for clipping on the screen
struct Cv {
    float x, y, z, w, c[8], s, t;
};

Cv lerp(const Cv& a, const Cv& b, float k) {
    Cv r;
    r.x = a.x + (b.x - a.x) * k, r.y = a.y + (b.y - a.y) * k, r.z = a.z + (b.z - a.z) * k, r.w = a.w + (b.w - a.w) * k;
    for (int i = 0; i < 8; ++i) r.c[i] = a.c[i] + (b.c[i] - a.c[i]) * k;
    r.s = a.s + (b.s - a.s) * k, r.t = a.t + (b.t - a.t) * k;
    return r;
}

// Cuts the polygon to one side of an edge: keep where sign * (x or y) <= sign * at
uint32_t clip_edge(const Cv* in, uint32_t n, Cv* out, bool y, float at, float sign) {
    uint32_t m = 0;
    for (uint32_t i = 0; i < n; ++i) {
        const Cv &a = in[i], &b = in[(i + 1u) % n];
        const float da = sign * ((y ? a.y : a.x) - at), db = sign * ((y ? b.y : b.x) - at);
        if (da <= 0.0f) out[m++] = a;
        if ((da < 0.0f && db > 0.0f) || (da > 0.0f && db < 0.0f)) out[m++] = lerp(a, b, da / (da - db));
    }
    return m;
}

uint32_t pack_color(const float* c) {
    uint32_t v = 0;
    for (int i = 0; i < 4; ++i) v |= static_cast<uint32_t>(fm::iround(fm::clamp(c[i], 0.0f, 255.0f))) << (24 - 8 * i);
    return v;
}

void put_vertex(I740Dev* d, const Cv& v) {
    // D3D samples pixels at their integer positions
    put(d, fm::bits(v.x - 0.5f)), put(d, fm::bits(v.y - 0.5f)), put(d, fm::bits(fm::clamp(v.z, 0.0f, 1.0f))), put(d, fm::bits(v.w));
    put(d, pack_color(v.c)), put(d, pack_color(v.c + 4));
    put(d, fm::bits(v.s / v.w)), put(d, fm::bits(v.t / v.w));
}

Cv card_vertex(const tnl::Batch& b, uint32_t i, const Draw& w) {
    const tnl::Vertex& v = b.vertex(i);
    Cv o;
    float q = 1.0f, s = 0.0f, t = 0.0f;
    if (w.tex) {
        const float* tc = b.tex(i, w.unit);
        q = tc[3], s = tc[0], t = tc[1];
    }
    o.x = v.x, o.y = v.y, o.z = v.z, o.w = v.rhw * q; // u = s / q with perspective through rhw * q
    for (int k = 0; k < 4; ++k) o.c[k] = static_cast<float>(v.argb >> (24 - 8 * k) & 255u), o.c[4 + k] = static_cast<float>(v.spec >> (24 - 8 * k) & 255u);
    o.s = s * v.rhw, o.t = t * v.rhw;
    return o;
}

bool draw_tris(FbDev* self, const pipe::State& st, const tnl::Batch& b) {
    I740Dev* d = dev_of(self);
    if (self->hw_lost || d->dead) return pipe_decline(*self, "draw: engine lost");
    if (b.verts < 3u) return true;
    Draw w;
    bool failed;
    if (!prepare(d, st, b.fill, w, failed, false)) return !failed;
    if (!load(d, w)) return false;
    const float cx0 = static_cast<float>(w.clip.x), cy0 = static_cast<float>(w.clip.y);
    const float cx1 = static_cast<float>(w.clip.x + w.clip.w), cy1 = static_cast<float>(w.clip.y + w.clip.h);
    constexpr uint32_t kTri = 3u * kVertexDwords, kMaxPoly = 9;
    uint32_t open = 0, hdr = 0; // dwords of the primitive being written, where its header is
    auto close = [&] {
        if (!open) return;
        uint32_t* p = batch_words(d) + hdr;
        p[0] = kCmdPrim | kPrimTriList | open, p[1] = open / kTri - 1u;
        open = 0;
    };
    auto tri = [&](const Cv& a, const Cv& c1, const Cv& c2) {
        if (open && (d->pos + kTri + kTail > kBatchDwords || open + kTri > kPrimMaxDwords)) close();
        if (!open) {
            if (!room(d, 2u + kTri)) return false;
            hdr = d->pos, d->pos += 2u;
        }
        put_vertex(d, a), put_vertex(d, c1), put_vertex(d, c2);
        open += kTri, ++d->triangles;
        return true;
    };
    for (uint32_t i = 0; i + 3u <= b.verts; i += 3u) {
        Cv p[kMaxPoly], q[kMaxPoly];
        for (uint32_t k = 0; k < 3u; ++k) p[k] = card_vertex(b, i + k, w);
        float x0 = p[0].x, x1 = p[0].x, y0 = p[0].y, y1 = p[0].y;
        for (uint32_t k = 1; k < 3u; ++k) x0 = fm::min(x0, p[k].x), x1 = fm::max(x1, p[k].x), y0 = fm::min(y0, p[k].y), y1 = fm::max(y1, p[k].y);
        if (x1 <= cx0 || x0 >= cx1 || y1 <= cy0 || y0 >= cy1) continue;
        uint32_t n = 3;
        if (x0 < cx0 || x1 > cx1 || y0 < cy0 || y1 > cy1) { // the card has no scissor: cut on the screen, exact for pixel centres
            n = clip_edge(p, n, q, false, cx0, -1.0f), n = clip_edge(q, n, p, false, cx1, 1.0f);
            n = clip_edge(p, n, q, true, cy0, -1.0f), n = clip_edge(q, n, p, true, cy1, 1.0f);
        }
        bool ok = true;
        for (uint32_t k = 1; ok && k + 1u < n; ++k) ok = tri(p[0], p[k], p[k + 1u]);
        if (!ok) return close(), pipe_decline(*self, "draw: no batch");
    }
    close();
    ++d->tri_batches;
    return true;
}

bool fixed_exact(FbDev* self, const pipe::State& st) {
    I740Dev* d = dev_of(self);
    return fixed_exact_by_notes(*self, [&] {
        Draw w;
        bool failed;
        (void)prepare(d, st, true, w, failed, true);
    });
}

// --- Clears ---

uint32_t pack565(const float* c) {
    auto field = [c](uint32_t i, float max) { return static_cast<uint32_t>(fm::iround(fm::clamp(c[i], 0.0f, 1.0f) * max)); };
    return field(0, 31.0f) << 11 | field(1, 63.0f) << 5 | field(2, 31.0f);
}

// The blitter writes through the fences, as the HAL's fills of tiled targets show
bool pipe_clear(FbDev* self, pipe::State& st, const pipe::Clear& c) {
    I740Dev* d = dev_of(self);
    if (self->hw_lost || d->dead) return pipe_decline(*self, "clear: engine lost");
    const bool all = c.mask & abi::kPipeClearNoMasks;
    pipe::Rect r;
    Dest t;
    if (const pipe::Surface& s = st.color[0]; (c.mask & abi::kPipeClearColor) && st.ncolor && s.valid() && clip_rect(st, s.width, s.height, r)) {
        if (s.fmt != PipeFmt::kB5G6R5Unorm) return pipe_decline(*self, "clear: colour format", static_cast<uint32_t>(s.fmt));
        const uint32_t m = all ? 7u : st.blend[0].color_mask & 7u;
        if (m && m != 7u) note(self, "colour mask of some channels");
        if (m && (!target_of(d, s, t) || !fill(d, t.off, t.pitch, 2, r.x, r.y, r.w, r.h, pack565(c.color)))) return pipe_decline(*self, "clear: 2D fill");
    }
    if (const pipe::Surface& s = st.zs; (c.mask & abi::kPipeClearDepth) && s.valid() && (all || st.ds.depth_write) && clip_rect(st, s.width, s.height, r)) {
        if (s.fmt != PipeFmt::kZ16Unorm) return pipe_decline(*self, "clear: depth format", static_cast<uint32_t>(s.fmt));
        if (!target_of(d, s, t)) return false;
        if (s.driver_zs) tile_depth(d, s.mem.vram, s.width, s.height);
        // the depth the card stores as z * 65535 (UNVERIFIED: the SDM calls it logarithmic)
        const uint32_t z = static_cast<uint32_t>(fm::iround(fm::clamp(c.depth, 0.0f, 1.0f) * 65535.0f));
        if (!fill(d, t.off, t.pitch, 2, r.x, r.y, r.w, r.h, z)) return pipe_decline(*self, "clear: 2D fill");
    }
    return true;
}

// --- Textures ---

uint64_t pipe_tex_size(FbDev*, const pipe::Texture& t) {
    if ((t.target != PipeTexTarget::k2D && t.target != PipeTexTarget::k1D) || t.depth != 1 || t.samples != 1 || !map_format(t.fmt)) return 0;
    if (!pow2(t.width) || !pow2(t.height) || t.width > 1u << kMapMaxLog2 || t.height > 1u << kMapMaxLog2 || t.levels > kMapMaxLevels) return 0;
    return tex_level_off(t, t.levels);
}

// Texels of a level in the HAL's tiles, through the CPU's view of local memory or the system pages
// Depth in its fence, which shows the CPU linear rows of Z16 (as z * 65535: UNVERIFIED)
bool zs_rows(I740Dev* d, const pipe::Texture& t, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint8_t* data, bool write) {
    const uint32_t pitch = zs_pitch(t.width);
    if (t.fmt != PipeFmt::kZ16Unorm || x + w > t.width || y + h > t.height || !in_vram(d, t.mem.vram, zs_bytes(t.width, t.height))) return false;
    tile_depth(d, t.mem.vram, t.width, t.height);
    hw_wait_idle(&d->base);
    uint8_t* p = cpu_at(d, t.mem.vram, zs_bytes(t.width, t.height));
    for (uint32_t j = 0; j < h; ++j) {
        uint8_t* row = p + uint64_t{y + j} * pitch + x * 2u;
        uint8_t* mem = data + size_t{j} * w * 2u;
        if (write) __builtin_memcpy(row, mem, w * 2u);
        else __builtin_memcpy(mem, row, w * 2u);
    }
    return true;
}

bool tex_rows(I740Dev* d, const pipe::Texture& t, uint32_t level, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint8_t* data, bool write) {
    if (!w || !h) return true;
    if (t.driver_zs) return !level && zs_rows(d, t, x, y, w, h, data, write);
    const uint32_t lw = mip_dim(t.width, level), lh = mip_dim(t.height, level), th = tile_rows(lh, 16);
    if (!t.driver_layout || level >= t.levels || x + w > lw || y + h > lh) return false;
    uint8_t* p = cpu_at(d, t.mem.vram + tex_level_off(t, level), tiled_bytes(lw, lh, 16));
    if (!p) return false;
    hw_wait_idle(&d->base);
    for (uint32_t j = 0; j < h; ++j)
        for (uint32_t i = 0; i < w; ++i) {
            uint8_t* at = p + tiled_offset(x + i, y + j, lw, th, 16);
            uint8_t* mem = data + (size_t{j} * w + i) * 2u;
            if (write) at[0] = mem[0], at[1] = mem[1];
            else mem[0] = at[0], mem[1] = at[1];
        }
    if (write) i740_mb(), d->tex_dirty = true;
    return true;
}

bool pipe_tex_write(FbDev* self, const pipe::Texture& t, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w, uint32_t h, const void* data) {
    return !layer && tex_rows(dev_of(self), t, level, x, y, w, h, const_cast<uint8_t*>(static_cast<const uint8_t*>(data)), true);
}

bool pipe_tex_read(FbDev* self, const pipe::Texture& t, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w, uint32_t h, void* data) {
    return !layer && tex_rows(dev_of(self), t, level, x, y, w, h, static_cast<uint8_t*>(data), false);
}

// Texel (x, y) of a tiled level for the software pipe
void view_texel(const pipe::TexelView& v, uint32_t x, uint32_t y, uint32_t, float out[4]) {
    const I740Dev* d = static_cast<const I740Dev*>(v.ctx);
    const uint8_t* p = cpu_at(d, v.off, tiled_bytes(v.width, v.height, 16));
    const uint32_t th = tile_rows(v.height, 16);
    uint32_t px = 0;
    if (p) {
        const uint8_t* at = p + tiled_offset(x, y, v.width, th, 16);
        px = at[0] | uint32_t{at[1]} << 8;
    }
    auto f = [px](uint32_t shift, uint32_t bits) { return static_cast<float>(px >> shift & ((1u << bits) - 1u)) / static_cast<float>((1u << bits) - 1u); };
    switch (v.fmt) {
    case PipeFmt::kB5G6R5Unorm: out[0] = f(11, 5), out[1] = f(5, 6), out[2] = f(0, 5), out[3] = 1.0f; break;
    case PipeFmt::kB5G5R5A1Unorm: out[0] = f(10, 5), out[1] = f(5, 5), out[2] = f(0, 5), out[3] = f(15, 1); break;
    default: out[0] = f(8, 4), out[1] = f(4, 4), out[2] = f(0, 4), out[3] = f(12, 4); break;
    }
}

bool cpu_tex_view(FbDev* self, const pipe::Texture& t, uint32_t level, pipe::TexelView& out) {
    I740Dev* d = dev_of(self);
    if (t.driver_zs || !t.driver_layout || !map_format(t.fmt) || level >= t.levels) return false;
    out = {};
    out.off = t.mem.vram + tex_level_off(t, level), out.width = mip_dim(t.width, level), out.height = mip_dim(t.height, level);
    out.fmt = t.fmt, out.texel = view_texel, out.ctx = d;
    return cpu_at(d, out.off, tiled_bytes(out.width, out.height, 16)) != nullptr;
}

uint64_t pipe_zs_size(FbDev*, PipeFmt fmt, uint32_t w, uint32_t h, uint32_t) {
    return fmt == PipeFmt::kZ16Unorm && w && w <= kTargetMaxW && h && h <= kTargetMaxH ? zs_bytes(w, h) : 0;
}

// Copies of one format and size by the blitter
bool pipe_blit(FbDev* self, const pipe::Surface& ds, const pipe::Rect& dr, const pipe::Surface& ss, const pipe::Rect& sr, abi::PipeFilter, bool mirror_x,
               bool mirror_y) {
    I740Dev* d = dev_of(self);
    const uint32_t cpp = pipe::fmt_info(ds.fmt).bytes;
    if (mirror_x || mirror_y || ds.fmt != ss.fmt || dr.w != sr.w || dr.h != sr.h || pipe::fmt_info(ds.fmt).compressed)
        return pipe_decline(*self, "blit: scaled, mirrored or converting");
    if (ds.driver_zs || ss.driver_zs || !ds.pitch || !ss.pitch) return pipe_decline(*self, "blit: driver layout");
    if ((cpp != 1u && cpp != 2u && cpp != 4u) || !in_vram(d, ds.mem.vram, ds.mem.size) || !in_vram(d, ss.mem.vram, ss.mem.size))
        return pipe_decline(*self, "blit: layout");
    if (!dr.w || !dr.h) return true;
    return copy(d, static_cast<uint32_t>(ds.mem.vram), ds.pitch, dr.x, dr.y, static_cast<uint32_t>(ss.mem.vram), ss.pitch, sr.x, sr.y, sr.w, sr.h, cpp) ||
           pipe_decline(*self, "blit: 2D copy");
}

void pipe_caps(FbDev*, abi::PipeCaps& c) {
    auto bit = [](auto e) { return 1u << static_cast<uint32_t>(e); };
    c.level = static_cast<uint32_t>(abi::PipeLevel::kFixed), c.features = abi::kPipeFeatHw;
    c.max_tex_size = 1u << kMapMaxLog2, c.max_fs_units = 1, c.max_targets = 1, c.max_attribs = pipe::kMaxAttribs;
    c.env_ops = bit(abi::PipeEnvOp::kReplace) | bit(abi::PipeEnvOp::kModulate) | bit(abi::PipeEnvOp::kInterpolate);
    c.blend_src = 0x3ffu | bit(abi::PipeBlendFactor::kSrcAlphaSaturate), c.blend_dst = 0x3ffu;
    c.blend_eqs = bit(abi::PipeBlendEq::kAdd), c.stencil_ops = 0;
    c.tex_wraps = bit(abi::PipeWrap::kRepeat) | bit(abi::PipeWrap::kMirroredRepeat) | bit(abi::PipeWrap::kClampToEdge) | bit(abi::PipeWrap::kClamp);
    c.fixed_flags = abi::kPipeFixedPolyStipple;
}

uint32_t pipe_fmt_caps(FbDev*, PipeFmt f) {
    uint32_t c = pipe::fmt_is_vertex(f) ? abi::kFmtCapVertex : 0u; // the CPU reads vertices
    if (map_format(f)) c |= abi::kFmtCapFilter;
    if (f == PipeFmt::kB5G6R5Unorm) c |= abi::kFmtCapRender | abi::kFmtCapBlend;
    return f == PipeFmt::kZ16Unorm ? c | abi::kFmtCapRender : c;
}

} // namespace

// Ends the batch with a store of its number and starts it from the FIFO
void submit(I740Dev* d) {
    if (!d->pos || d->dead) return;
    put(d, kCtlStore), put(d, card_at(d, d->cmd_off + kStatusSeq)), put(d, static_cast<uint32_t>(++d->seq));
    if (d->pos & 1u) put(d, kCmdNoop);
    const uint32_t addr = card_at(d, d->cmd_off + uint64_t{d->batch} * kBatchBytes), qwords = d->pos / 2u;
    i740_mb();
    if (!fifo_room(d, 2)) return;
    w32(d->mmio, kRegLpFifo, kCtlBatch | (qwords - 1u)), w32(d->mmio, kRegLpFifo, addr);
    d->batch_seq[d->batch] = d->seq, ++d->batches;
    d->batch = (d->batch + 1u) % kBatches, d->pos = 0;
}

namespace {
void update_done(I740Dev* d) {
    const uint64_t v = (d->seq & ~uint64_t{0xffffffffu}) | status_seq(d);
    d->done = v > d->seq ? v - (uint64_t{1} << 32) : v;
}
} // namespace

bool wait_seq(I740Dev* d, uint64_t seq) {
    if (!seq || d->done >= seq) return true;
    auto passed = [&] { return update_done(d), d->done >= seq; };
    if (poll(d, kLockupUs, passed)) return true;
    lockup(d, "batch");
    if (!d->dead && passed()) return true;
    d->dead = d->base.hw_lost = true;
    return false;
}

uint64_t hw_fence(FbDev* self) {
    I740Dev* d = dev_of(self);
    submit(d);
    return d->seq;
}

bool hw_fence_passed(FbDev* self, uint64_t token) {
    I740Dev* d = dev_of(self);
    if (d->done < token) update_done(d);
    return d->done >= token;
}

// A freed depth buffer gives its fence back
void hw_vram_free(FbDev* self, uint64_t off, uint64_t bytes) {
    I740Dev* d = dev_of(self);
    for (uint32_t i = 0; i < kFences; ++i) {
        Fence& f = d->fence[i];
        if (!f.pitch || f.start < off || f.start >= off + bytes) continue;
        submit(d), hw_wait_idle(self);
        f = {};
        w32(d->mmio, kRegFence + 4u * i, 0);
    }
}

// The GART, the batches and the status page, then the pipe hooks
bool init_3d(I740Dev* d) {
    if (!gart_open(d->ring, d->bdf, d->agp)) return false;
    d->aper_bus = d->agp.aper_pa;
    g_gart.reset();
    if (!g_gart.init(kSysOff, d->agp.aper_size)) return gart_close(d->ring, d->agp), false;
    d->agp_on = true;
    FbDev& b = d->base;
    b.sys_limit = d->agp.aper_size;
    uint8_t* cpu = nullptr;
    if (!sys_take(&b, kCmdBytes, d->cmd_off, cpu)) return d->agp_on = false, b.sys_limit = 0, gart_close(d->ring, d->agp), false;
    d->cmd = cpu;
    init_pipe(d);
    return true;
}

void init_pipe(I740Dev* d) {
    FbDev& b = d->base;
    b.hw_sys_take = sys_take, b.hw_sys_give = sys_give, b.hw_sys_cpu = sys_cpu, b.pipe_tex_sys = true;
    b.hw_fence = hw_fence, b.hw_fence_passed = hw_fence_passed, b.hw_vram_free = hw_vram_free;
    b.pipe_caps = pipe_caps, b.pipe_fmt_caps = pipe_fmt_caps;
    b.pipe_tex_size = pipe_tex_size, b.pipe_tex_write = pipe_tex_write, b.pipe_tex_read = pipe_tex_read;
    b.pipe_zs_size = pipe_zs_size, b.pipe_clear = pipe_clear, b.pipe_blit = pipe_blit, b.draw_tris = draw_tris;
    b.fixed_exact = fixed_exact, b.cpu_tex_view = cpu_tex_view;
    b.hw_3d_accel = true;
    // the SDM's vertex ranges, X 0 to 2047 and Y 0 to 1023: tnl cuts to them, the driver to the scissor
    b.tnl_coord_min = 0.0f, b.tnl_coord_max = static_cast<float>(kTargetMaxW - 1u);
}

} // namespace fb::i740
