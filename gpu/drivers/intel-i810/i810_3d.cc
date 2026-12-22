// intel-i810: fixed-function triangles of the shared T&L layer, clears, textures and blits of the pipe commands
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// State and vertex layout of the Mesa i810 driver (i810state.c, i810texstate.c, i810vb.c), the instructions as the i810
// DRM of mesa-remeber emits them (i810_submit.c).

#include "drivers/intel-i810/state.h"

namespace fb::i810 {
namespace {

// --- Surfaces ---

struct Dest {
    uint32_t off = 0, pitch = 0, tiling = 0, height = 0;
    uint32_t fence = 0; // start of the tiled buffer, height its rows
};

// First pixel, pitch and tiling of a surface the pipe hands over
bool dest_of(const FbDev* dev, const pipe::Surface& s, Dest& d) {
    d.off = d.fence = static_cast<uint32_t>(s.mem.vram), d.pitch = s.pitch, d.tiling = s.tiling, d.height = s.height;
    if (s.driver_zs) {
        d.pitch = dest_pitch(s.width), d.tiling = kTiling;
    } else if (!s.pitch) {
        const Layout l = layout_of(s);
        d.off += static_cast<uint32_t>(l.offset(s.level)), d.pitch = l.pitch;
        if (l.tiled) d.tiling = kTiling, d.height = l.rows();
    }
    return mapped(dev_of(dev), s.mem.vram, s.mem.size) && s.samples == 1 && s.layers == 1 && d.pitch;
}

// A target of the 3D engine: 565 or Z16 on a 4 KiB boundary, pitch of 512 bytes to 4 KiB
bool target_of(const FbDev* dev, const pipe::Surface& s, Dest& d) {
    if (!dest_of(dev, s, d) || (d.off & ~kDestAddrMask) || dest_pitch_code(d.pitch) < 0 || s.width > kMaxTarget || s.height > kMaxTarget ||
        s.width * 2u > d.pitch)
        return pipe_decline(*dev, "target layout", s.width);
    return true;
}

// Fences for the tiled surfaces before the work that reads or writes them goes out
bool fence_for(I810Dev* d, const Dest& t) { return !t.tiling || surface_fence(d, t.fence, t.tiling, t.pitch, t.height); }

void put_ring(I810Dev* d, const uint32_t* w, uint32_t n) {
    for (uint32_t i = 0; i < n; ++i) ring_put(d, w[i]);
}

// --- State ---

constexpr uint32_t kCtxMax = 72;
struct Ctx {
    uint32_t w[kCtxMax];
    uint32_t n = 0;
    void put(uint32_t v) {
        if (n < kCtxMax) w[n++] = v;
    }
    bool operator==(const Ctx& o) const { return n == o.n && !__builtin_memcmp(w, o.w, n * 4u); }
};

struct Draw {
    Ctx ctx;
    Maps maps;
    Dest color, depth, tex[2];
    uint32_t vdw = 5;        // dwords per vertex
    bool spec = false;       // the specular and fog dword
    bool sum_rgb = false;    // the specular colour added to the diffuse one before texturing (i810 colour sum)
};

uint32_t wrap_code(const FbDev* dev, const pipe::Sampler& s, uint32_t axis, bool one_d) {
    abi::PipeWrap w = one_d && axis ? abi::PipeWrap::kRepeat : s.wrap[axis];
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

// Levels the hardware samples: the LOD clamps select them (i810SetTexImages)
void level_range(const pipe::TexBinding& b, uint32_t& first, uint32_t& last) {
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

// S2.4 with the offset of 0.75 the Mesa driver adds (i810ComputeLodBias)
uint32_t lod_bias(const FbDev* dev, float bias) {
    int32_t b = fm::iround(bias * 16.0f) + 12;
    if (b > 63 || b < -64) note(dev, "texture LOD bias outside of -4.75 to 3.1875");
    b = b > 63 ? 63 : b < -64 ? -64 : b;
    return static_cast<uint32_t>(b) & 0x7fu;
}

bool texture_ok(const FbDev* dev, const pipe::Texture& t) {
    const bool rect = t.target == PipeTexTarget::kRect;
    if ((t.target != PipeTexTarget::k2D && t.target != PipeTexTarget::k1D && !rect) || t.depth != 1 || t.samples != 1 || t.stencil ||
        !tex_format(t.fmt))
        return false;
    if (!t.driver_layout && !t.tiling) return false;
    if (rect) return t.width <= kMaxRect && t.height <= kMaxRect && t.levels == 1;
    if (!pow2(t.width) || !pow2(t.height) || t.width > 1u << kMaxTexLog2 || t.height > 1u << kMaxTexLog2) return false;
    if (!swizzle_ok(t)) note(dev, "texture swizzle");
    return true;
}

// MAP_INFO, coordinate set, filter, LOD control and limits of a map
void map_words(I810Dev* d, const pipe::TexBinding& b, uint32_t map, Draw& w) {
    const FbDev* dev = &d->base;
    const pipe::Texture& t = b.tex;
    const pipe::Sampler& s = b.samp;
    const bool rect = t.target == PipeTexTarget::kRect;
    uint32_t first = 0, last = 0, pitch = 0;
    uint64_t base = t.mem.vram;
    bool fenced = t.tiling != 0;
    if (fenced) {
        pitch = t.pitch;
        w.tex[map] = Dest{static_cast<uint32_t>(t.mem.vram), t.pitch, t.tiling, t.height, static_cast<uint32_t>(t.mem.vram)};
    } else {
        const Layout l(t);
        level_range(b, first, last);
        base += l.offset(first), pitch = l.pitch, fenced = l.tiled;
        if (fenced) w.tex[map] = Dest{static_cast<uint32_t>(base), l.pitch, kTiling, l.rows(), static_cast<uint32_t>(t.mem.vram)};
    }
    const uint32_t lw = Layout::dim(t.width, first), lh = Layout::dim(t.height, first);
    Ctx& c = w.ctx;
    c.put(kOpMapInfo);
    c.put(map << 28 | tex_format(t.fmt) | (fenced ? kMi1FenceRegs : 0u) | map_pitch_code(pitch));
    c.put(rect ? (lh - 1u) << 16 | (lw - 1u) : kMi2Log2 | log2_floor(lh) << 16 | log2_floor(lw));
    c.put(static_cast<uint32_t>(base));
    const bool one_d = t.target == PipeTexTarget::k1D;
    c.put(kOpMapCoordSets | map << 16 | kMcsUpdateNorm | (rect ? 0u : kMcsNorm) | kMcsUpdateV | wrap_code(dev, s, 1, one_d) << 4 | kMcsUpdateU |
          wrap_code(dev, s, 0, one_d));
    uint32_t mip = kMipNone;
    if (last > first) {
        if (s.mip == abi::PipeMipFilter::kLinear && !is_i815(d)) note(dev, "linear mipmap filter, the i810 dithers between levels");
        mip = s.mip == abi::PipeMipFilter::kNearest ? kMipNearest : is_i815(d) ? kMipLinear : kMipDither;
    }
    const bool mag_only = s.max_lod <= 0.0f && s.min_lod <= 0.0f;
    const abi::PipeFilter minf = mag_only ? s.mag : s.min;
    c.put(kOpMapFilter | map << 16 | kMfUpdateAniso | kMfUpdateMip | mip << 6 | kMfUpdateMag | (s.mag == abi::PipeFilter::kLinear ? kMfMagLinear : 0u) |
          kMfUpdateMin | (minf == abi::PipeFilter::kLinear ? kMfMinLinear : 0u));
    c.put(kOpMapLodCtl | map << 16 | kMlcDither12 | kMlcUpdateBias | lod_bias(dev, s.lod_bias));
    c.put(kOpMapLodLimits | map << 16 | kMllUpdateMax | kMllUpdateMin | (last - first));
}

// Unused maps read the scratch page, as the i810 DRM points them before 3D work
void idle_map(const I810Dev* d, uint32_t map, Ctx& c) {
    c.put(kOpMapInfo), c.put(map << 28 | kMi1Fmt16 | 2u), c.put(kMi2Log2), c.put(d->scratch_off);
    c.put(kOpMapCoordSets | map << 16 | kMcsUpdateNorm | kMcsNorm | kMcsUpdateV | kMcsUpdateU);
    c.put(kOpMapFilter | map << 16 | kMfUpdateAniso | kMfUpdateMip | kMfUpdateMag | kMfUpdateMin);
    c.put(kOpMapLodCtl | map << 16 | kMlcDither12 | kMlcUpdateBias);
    c.put(kOpMapLodLimits | map << 16 | kMllUpdateMax | kMllUpdateMin);
}

// The 4x4 stipple of the hardware for a pattern with that period; row k of the target in nibble k, MSB the left pixel
bool stipple_word(const pipe::State& st, uint32_t height, uint32_t& word) {
    const pipe::CoordRows cr = pipe::coord_rows(st.rs.flags, st.rs.coord_row, height);
    uint32_t rows[32];
    for (uint32_t y = 0; y < 32; ++y)
        rows[y] = st.rs.poly_stipple[static_cast<uint32_t>(fm::ifloor(cr.scale * (static_cast<float>(y) + 0.5f) + cr.offset)) & 31u];
    word = 0;
    for (uint32_t y = 0; y < 32; ++y) {
        const uint32_t r = rows[y], n = r >> 28;
        if (r != n * 0x11111111u || r != rows[y & 3u]) return false;
        if (y < 4u) word |= n << (4u * y);
    }
    return true;
}

// False: nothing to draw, with failed set nothing the hardware can do
bool prepare(I810Dev* d, const pipe::State& st, const tnl::Batch& b, Draw& w, bool& failed) {
    const FbDev* dev = &d->base;
    const pipe::Surface &zs = st.zs, none{}, &color = st.ncolor ? st.color[0] : none;
    failed = true;
    if (!color.valid() && !zs.valid()) return pipe_decline(*dev, "draw: no target");
    if (color.valid() && color.fmt != PipeFmt::kB5G6R5Unorm) return pipe_decline(*dev, "draw: colour format", static_cast<uint32_t>(color.fmt));
    if (zs.valid() && zs.fmt != PipeFmt::kZ16Unorm) return pipe_decline(*dev, "draw: depth format", static_cast<uint32_t>(zs.fmt));
    if ((color.valid() && !target_of(dev, color, w.color)) || (zs.valid() && !target_of(dev, zs, w.depth))) return false;
    uint32_t wd = kMaxTarget, ht = kMaxTarget;
    if (color.valid()) wd = color.width, ht = color.height;
    if (zs.valid()) wd = wd < zs.width ? wd : zs.width, ht = ht < zs.height ? ht : zs.height;
    pipe::Rect clip;
    if (!clip_rect(st, wd, ht, clip)) return failed = false;
    failed = false;
    const Dest& cb = color.valid() ? w.color : w.depth; // without a colour buffer the depth buffer takes the writes nobody enables
    const Dest& zb = zs.valid() ? w.depth : cb;
    Ctx& c = w.ctx;
    c.put(kCmdDestBuffer), c.put(cb.off | static_cast<uint32_t>(dest_pitch_code(cb.pitch)));
    c.put(kCmdZBuffer), c.put(zb.off | static_cast<uint32_t>(dest_pitch_code(zb.pitch)));
    c.put(kOpDestVars), c.put(kDvPf565);
    c.put(kOpDrawRect), c.put(kDr1ClipEnable), c.put(0), c.put((ht - 1u) << 16 | (wd - 1u)), c.put(0);
    const bool scissor = clip.x || clip.y || clip.w != wd || clip.h != ht;
    c.put(kOpScissor | kScUpdate | (scissor ? kScEnable : 0u));
    c.put(kOpScissorInfo), c.put(clip.y << 16 | clip.x), c.put((clip.y + clip.h - 1u) << 16 | (clip.x + clip.w - 1u));

    // Textures and combiner
    Maps& maps = w.maps;
    const uint32_t units = tnl::tex_units(st);
    for (uint32_t u = 0; u < abi::kPipeFixedUnits; ++u) {
        if (!(units >> u & 1u)) continue;
        if (!texture_ok(dev, st.tex[1][u].tex)) {
            note(dev, "texture of this size, format or target");
            continue;
        }
        if (maps.n == 2u) {
            note(dev, "a third texture unit");
            break;
        }
        maps.of_unit[u] = static_cast<int32_t>(maps.n), maps.unit[maps.n++] = u;
    }
    Combiner comb;
    for (uint32_t m = 0; m < maps.n; ++m)
        if (!env_stages(dev, st, maps, m, comb)) note(dev, "texture environment");
    finish_stages(comb);
    c.put(kOpMapTexels | kMtUpdate1 | kMtCoord1 | kMtMap1 | (maps.n > 1u ? kMtEnable1 : 0u) | kMtUpdate0 | (maps.n ? kMtEnable0 : 0u));
    for (uint32_t m = 0; m < 2u; ++m) {
        if (m < maps.n) map_words(d, st.tex[1][maps.unit[m]], m, w);
        else idle_map(d, m, c);
    }
    for (uint32_t s = 0; s < kStages; ++s) c.put(comb.color[s]);
    for (uint32_t s = 0; s < kStages; ++s) c.put(comb.alpha[s]);
    c.put(kOpColorFactor), c.put(comb.factor);

    // Fragments
    const pipe::Fixed& ff = *st.ff;
    const pipe::Blend& bl = st.blend[0];
    const bool ztest = zs.valid() && st.ds.depth_test, zwrite = ztest && st.ds.depth_write;
    c.put(kOpLcs | kLcsUpdateZ | (ztest ? compare_code(st.ds.depth_func) : compare_code(abi::PipeCompare::kAlways)) << 16 | kLcsUpdateWidth |
          kLcsWidth1 | kLcsUpdateInterp | kLcsUpdateCull | kLcsCullOff);
    const bool blend = color.valid() && bl.enable;
    if (color.valid() && bl.logic && bl.logic_op != abi::PipeLogicOp::kCopy) note(dev, "logic operation");
    if (blend && (bl.eq_rgb != abi::PipeBlendEq::kAdd)) note(dev, "blend equation");
    const bool fog = ff.fog != abi::PipeFog::kOff, sum = pipe::color_sum(ff);
    w.spec = fog || (sum && is_i815(d));
    w.sum_rgb = sum && !is_i815(d);
    if (w.sum_rgb && maps.n) note(dev, "colour sum after texturing on the i810");
    const bool atest = ff.alpha_func != abi::PipeCompare::kAlways;
    c.put(kOpBool1 | kB1Updates | kB1AlphaSetup | (sum && is_i815(d) ? kB1Spec : 0u) | (fog ? kB1Fog : 0u) | (atest ? kB1AlphaTest : 0u) |
          (blend ? kB1Blend : 0u) | (ztest ? kB1ZTest : 0u));
    const uint32_t cmask = bl.color_mask & 7u;
    if (color.valid() && cmask && cmask != 7u) note(dev, "colour mask of some channels");
    c.put(kOpBool2 | kB2Updates | kB2MapCache | (color.valid() && cmask ? kB2FbWrite : 0u) | (zwrite ? kB2ZbWrite : 0u));
    w.vdw = 5u + (w.spec ? 1u : 0u) + 2u * maps.n;
    c.put(kOpVertexFmt | maps.n << 8 | (w.spec ? kVfSpecFog : 0u) | kVfRgba | kVfXyzw);
    c.put(kOpPvRule | kPvRule), c.put(kOpAntialias | kAaDefault);
    const uint32_t src = blend ? blend_factor(dev, bl.src_rgb, false) : 2u, dst = blend ? blend_factor(dev, bl.dst_rgb, true) : 1u;
    c.put(kOpSrcDestMono | kSdmUpdate | src << 6 | dst);
    const uint32_t ref = unorm8(ff.alpha_ref);
    if (atest && ff.alpha_func != abi::PipeCompare::kNever && (ref & kZaRefReserved)) note(dev, "alpha test reference of 5 bits");
    c.put(kOpZbiasAlpha | kZaUpdate | compare_code(ff.alpha_func) << 9 | (ref & ~kZaRefReserved));
    const uint32_t fc = static_cast<uint32_t>(unorm8(ff.fog_color[0]) << 16 | unorm8(ff.fog_color[1]) << 8 | unorm8(ff.fog_color[2]));
    c.put(kOpFogColor | (fc & ~kFogReserved));
    uint32_t stip = 0;
    const bool stipple = b.fill && (st.rs.flags & abi::kPipeRsPolyStipple);
    if (stipple && !stipple_word(st, ht, stip)) note(dev, "polygon stipple of more than 4x4 pixels"), stip = 0xffff;
    c.put(kOpStipple), c.put(stipple && stip != 0xffffu ? kStippleEnable | stip : 0u);
    return true;
}

// Emits the state the card does not hold, behind a flush when textures may hold new texels
bool load(I810Dev* d, const Draw& w) {
    if (!fence_for(d, w.color) || !fence_for(d, w.depth) || !fence_for(d, w.tex[0]) || !fence_for(d, w.tex[1]))
        return pipe_decline(d->base, "draw: no fence for a tiled surface");
    const bool same = d->ctx_valid && d->ctx.size() == w.ctx.n && !__builtin_memcmp(d->ctx.data(), w.ctx.w, w.ctx.n * 4u);
    use_engine(d, I810Dev::Engine::k3d);
    if (same && !d->tex_dirty) return true;
    if (!ring_begin(d, w.ctx.n + 3u)) return false;
    ring_put(d, kMiFlush); // the map cache drops texels written since
    put_ring(d, w.ctx.w, w.ctx.n);
    if ((w.ctx.n + 1u) & 1u) ring_put(d, kMiNoop);
    if (!d->ctx.resize(w.ctx.n)) return false;
    __builtin_memcpy(d->ctx.data(), w.ctx.w, w.ctx.n * 4u);
    d->ctx_valid = true, d->tex_dirty = false;
    return true;
}

// --- Clears ---

uint32_t pack565(const float* c) {
    auto field = [c](uint32_t i, float max) { return static_cast<uint32_t>(fm::iround(fm::clamp(c[i], 0.0f, 1.0f) * max)); };
    return field(0, 31.0f) << 11 | field(1, 63.0f) << 5 | field(2, 31.0f);
}

bool fill_surface(I810Dev* d, const pipe::Surface& s, const pipe::Rect& r, uint32_t px) {
    Dest t;
    if (!dest_of(&d->base, s, t)) return pipe_decline(d->base, "clear: layout");
    if (!fence_for(d, t)) return pipe_decline(d->base, "clear: no fence for a tiled surface");
    return fill(d, t.off, t.pitch, 2, r.x, r.y, r.w, r.h, px) || pipe_decline(d->base, "clear: 2D fill");
}

bool pipe_clear(FbDev* self, pipe::State& st, const pipe::Clear& c) {
    I810Dev* d = dev_of(self);
    if (self->hw_lost) return pipe_decline(*self, "clear: engine lost");
    const bool all = c.mask & abi::kPipeClearNoMasks;
    pipe::Rect r;
    if (const pipe::Surface& s = st.color[0]; (c.mask & abi::kPipeClearColor) && st.ncolor && s.valid() && clip_rect(st, s.width, s.height, r)) {
        if (s.fmt != PipeFmt::kB5G6R5Unorm) return pipe_decline(*self, "clear: colour format", static_cast<uint32_t>(s.fmt));
        const uint32_t m = all ? 7u : st.blend[0].color_mask & 7u;
        if (m && m != 7u) note(self, "colour mask of some channels");
        if (m && !fill_surface(d, s, r, pack565(c.color))) return false;
    }
    if (const pipe::Surface& s = st.zs; (c.mask & abi::kPipeClearDepth) && s.valid() && (all || st.ds.depth_write) && clip_rect(st, s.width, s.height, r)) {
        if (s.fmt != PipeFmt::kZ16Unorm) return pipe_decline(*self, "clear: depth format", static_cast<uint32_t>(s.fmt));
        if (!fill_surface(d, s, r, static_cast<uint32_t>(fm::iround(fm::clamp(c.depth, 0.0f, 1.0f) * 65535.0f)))) return false;
    }
    return true;
}

// --- Triangles ---

bool draw_tris(FbDev* self, const pipe::State& st, const tnl::Batch& b) {
    I810Dev* d = dev_of(self);
    if (self->hw_lost) return pipe_decline(*self, "draw: engine lost");
    if (b.verts < 3u) return true;
    Draw w;
    bool failed;
    if (!prepare(d, st, b, w, failed)) return !failed;
    if (!load(d, w)) return false;

    // Projective coordinates: rhw * q of the first map and s / q, exact for q of the other map in proportion to it
    const uint32_t q_unit = w.maps.n ? w.maps.unit[0] : 0;
    bool projective = false;
    for (uint32_t m = 0; m < w.maps.n && !projective; ++m)
        for (uint32_t i = 0; i < b.verts && !projective; ++i) projective = b.tex(i, w.maps.unit[m])[3] != 1.0f;
    if (projective && w.maps.n > 1u)
        for (uint32_t i = 0; i + 3u <= b.verts; i += 3u) {
            float k[3];
            for (uint32_t j = 0; j < 3u; ++j) k[j] = b.tex(i + j, w.maps.unit[1])[3] / b.tex(i + j, q_unit)[3];
            if (k[0] != k[1] || k[0] != k[2]) {
                note(self, "projective coordinates of two units");
                break;
            }
        }

    const uint32_t per_packet = kMaxPrimDwords / (3u * w.vdw) * 3u;
    bool clamps = false; // the sum at the vertices is exact while no channel saturates
    for (uint32_t at = 0; at + 3u <= b.verts;) {
        uint32_t n = (b.verts - at) / 3u * 3u;
        n = n < per_packet ? n : per_packet;
        const uint32_t dw = n * w.vdw;
        if (!ring_begin(d, dw + 2u)) return pipe_decline(*self, "draw: the ring stopped");
        ring_put(d, kOpPrimitive | 0u << 18 | (dw - 1u)); // triangle list
        for (uint32_t i = at; i < at + n; ++i) {
            const tnl::Vertex& v = b.vertex(i);
            if (w.sum_rgb && !clamps)
                for (uint32_t k = 0; k < 24u; k += 8u) clamps |= (v.argb >> k & 255u) + (v.spec >> k & 255u) > 255u;
            const float q = projective ? b.tex(i, q_unit)[3] : 1.0f;
            ring_put(d, fm::bits(v.x - 0.5f)), ring_put(d, fm::bits(v.y - 0.5f)); // the hardware samples at integer positions
            ring_put(d, fm::bits(fm::clamp(v.z, 0.0f, 1.0f))), ring_put(d, fm::bits(v.rhw * q));
            ring_put(d, w.sum_rgb ? tnl::color_with_spec(v) : v.argb);
            if (w.spec) ring_put(d, v.spec);
            for (uint32_t m = 0; m < w.maps.n; ++m) {
                const float* t = b.tex(i, w.maps.unit[m]);
                const float tq = projective ? t[3] : 1.0f;
                ring_put(d, fm::bits(t[0] / tq)), ring_put(d, fm::bits(t[1] / tq));
            }
        }
        if (!(dw & 1u)) ring_put(d, kMiNoop);
        at += n;
        d->triangles += n / 3u;
    }
    if (clamps) note(self, "colour sum beyond full intensity");
    ++d->tri_batches;
    return true;
}

// --- Textures ---

uint64_t pipe_tex_size(FbDev*, const pipe::Texture& t) {
    const bool flat = t.target == PipeTexTarget::k2D || t.target == PipeTexTarget::k1D || t.target == PipeTexTarget::kRect;
    if (!flat || t.depth != 1 || t.samples != 1 || !t.width || !t.height || t.levels > kTexLevels) return 0;
    if (t.fmt == PipeFmt::kZ16Unorm) return t.levels == 1 && t.width <= kMaxTarget && t.height <= kMaxTarget ? Layout(t).bytes() : 0;
    if (!tex_format(t.fmt) || t.width > kMaxTarget || t.height > kMaxTarget) return 0;
    if ((!pow2(t.width) || !pow2(t.height)) && t.levels > 1) return 0;
    return Layout(t).bytes();
}

// A fence covers a power of two on a boundary of its size
uint64_t pipe_tex_align(FbDev* self, const pipe::Texture& t) {
    const Layout l(t);
    return l.tiled && pipe_tex_size(self, t) ? l.bytes() : 0;
}

// Depth in X tiles, as the X driver gives DRI (I810SetTiledMemory)
uint64_t pipe_zs_size(FbDev*, PipeFmt fmt, uint32_t w, uint32_t h, uint32_t) {
    return fmt == PipeFmt::kZ16Unorm && w && w <= kMaxTarget && h && h <= kMaxTarget ? tiled_bytes(dest_pitch(w), h) : 0;
}
uint64_t pipe_zs_align(FbDev* self, PipeFmt fmt, uint32_t w, uint32_t h, uint32_t pitch) { return pipe_zs_size(self, fmt, w, h, pitch); }

bool tex_rows(I810Dev* d, const pipe::Texture& t, uint32_t level, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint8_t* data, bool write) {
    if (!w || !h) return true;
    const uint32_t cpp = pipe::fmt_info(t.fmt).bytes;
    uint32_t pitch = 0, rows = t.height;
    uint64_t base = t.mem.vram;
    bool tiled = t.driver_zs;
    if (t.driver_zs) {
        pitch = dest_pitch(t.width);
    } else {
        const Layout l(t);
        pitch = l.pitch, base += l.offset(level), tiled = l.tiled, rows = l.rows();
    }
    if (cpp != 2u || level >= t.levels || !mapped(d, base + uint64_t{y} * pitch + x * cpp, uint64_t{h - 1u} * pitch + w * cpp)) return false;
    // the CPU reaches tiled texels through the fence of the buffer, held until the rows are done
    if (tiled && !surface_fence(d, t.mem.vram, kTiling, pitch, rows, true)) return false;
    hw_wait_idle(&d->base);
    auto* p = reinterpret_cast<volatile uint8_t*>(d->base.pixels) + base;
    for (uint32_t j = 0; j < h; ++j) {
        volatile uint8_t* row = p + uint64_t{y + j} * pitch + x * cpp;
        uint8_t* mem = data + size_t{j} * w * cpp;
        for (uint32_t i = 0; i < w * cpp; ++i) {
            if (write) row[i] = mem[i];
            else mem[i] = row[i];
        }
    }
    if (write) i810_mb(), d->tex_dirty = true;
    if (tiled) fence_unpin(d, static_cast<uint32_t>(t.mem.vram));
    return true;
}

bool pipe_tex_write(FbDev* self, const pipe::Texture& t, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w, uint32_t h, const void* data) {
    return !layer && tex_rows(dev_of(self), t, level, x, y, w, h, const_cast<uint8_t*>(static_cast<const uint8_t*>(data)), true);
}

bool pipe_tex_read(FbDev* self, const pipe::Texture& t, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w, uint32_t h, void* data) {
    return !layer && tex_rows(dev_of(self), t, level, x, y, w, h, static_cast<uint8_t*>(data), false);
}

// Copies of one format and size by the blitter, also of tiled surfaces through their fences
bool pipe_blit(FbDev* self, const pipe::Surface& ds, const pipe::Rect& dr, const pipe::Surface& ss, const pipe::Rect& sr, abi::PipeFilter, bool mirror_x,
               bool mirror_y) {
    I810Dev* d = dev_of(self);
    const uint32_t cpp = pipe::fmt_info(ds.fmt).bytes;
    if (mirror_x || mirror_y || ds.fmt != ss.fmt || dr.w != sr.w || dr.h != sr.h || pipe::fmt_info(ds.fmt).compressed)
        return pipe_decline(*self, "blit: scaled, mirrored or converting");
    if (ds.driver_zs || ss.driver_zs) return pipe_decline(*self, "blit: depth at the pitch of the driver"); // gpu-srv copies on the CPU
    Dest dt, st;
    if ((cpp != 1u && cpp != 2u && cpp != 4u) || !dest_of(self, ds, dt) || !dest_of(self, ss, st)) return pipe_decline(*self, "blit: layout");
    if (!fence_for(d, dt) || !fence_for(d, st)) return pipe_decline(*self, "blit: no fence for a tiled surface");
    if (!dr.w || !dr.h) return true;
    return copy(d, dt.off, dt.pitch, dr.x, dr.y, st.off, st.pitch, sr.x, sr.y, sr.w, sr.h, cpp) || pipe_decline(*self, "blit: 2D copy");
}

void pipe_caps(FbDev*, abi::PipeCaps& c) {
    auto bit = [](auto e) { return 1u << static_cast<uint32_t>(e); };
    c.level = static_cast<uint32_t>(abi::PipeLevel::kFixed), c.features = abi::kPipeFeatHw;
    c.max_tex_size = 1u << kMaxTexLog2, c.max_fs_units = 2, c.max_targets = 1, c.max_attribs = pipe::kMaxAttribs;
    c.max_point_size = c.max_line_width = fm::bits(64.0f);
    c.env_ops = bit(PipeEnvOp::kReplace) | bit(PipeEnvOp::kModulate) | bit(PipeEnvOp::kAdd) | bit(PipeEnvOp::kAddSigned) |
                bit(PipeEnvOp::kInterpolate) | bit(PipeEnvOp::kSubtract);
    c.blend_src = 0x3ffu | bit(abi::PipeBlendFactor::kSrcAlphaSaturate), c.blend_dst = 0x3ffu;
    c.blend_eqs = bit(abi::PipeBlendEq::kAdd), c.stencil_ops = 0;
    c.tex_wraps = bit(abi::PipeWrap::kRepeat) | bit(abi::PipeWrap::kMirroredRepeat) | bit(abi::PipeWrap::kClampToEdge) | bit(abi::PipeWrap::kClamp);
    c.fixed_flags = abi::kPipeFixedCrossbar | abi::kPipeFixedRect;
}

uint32_t pipe_fmt_caps(FbDev*, PipeFmt f) {
    uint32_t c = pipe::fmt_is_vertex(f) ? abi::kFmtCapVertex : 0u; // the CPU reads vertices
    if (tex_format(f)) c |= abi::kFmtCapFilter;
    if (f == PipeFmt::kB5G6R5Unorm) c |= abi::kFmtCapRender | abi::kFmtCapBlend;
    return f == PipeFmt::kZ16Unorm ? c | abi::kFmtCapRender : c;
}

} // namespace

void init_pipe(FbDev& b) {
    b.pipe_caps = pipe_caps, b.pipe_fmt_caps = pipe_fmt_caps;
    b.pipe_tex_size = pipe_tex_size, b.pipe_tex_write = pipe_tex_write, b.pipe_tex_read = pipe_tex_read;
    b.pipe_zs_size = pipe_zs_size, b.pipe_zs_align = pipe_zs_align, b.pipe_tex_align = pipe_tex_align;
    b.pipe_clear = pipe_clear, b.pipe_blit = pipe_blit, b.draw_tris = draw_tris;
    b.hw_dual_tex = true;
    // DR4 and the vertices: the Mesa driver only sent positions inside the drawing rectangle, no guard band is known
    b.tnl_coord_min = 0.0f, b.tnl_coord_max = static_cast<float>(kMaxTarget);
}

} // namespace fb::i810
