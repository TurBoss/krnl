// Intel multisampled surfaces: layout, clears, copies and resolves
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Multisampled textures live in the driver's layout only (FbDev::pipe_tex_size), all Y-tiled and without compression:
//  - colour (MSFMT_MSS) is an array slice per sample, so each sample can also be addressed as a surface of its own;
//  - depth and stencil (MSFMT_DEPTH_STENCIL) are single surfaces whose 2x2 pixel blocks are repeated once per sample,
//    sx blocks wide and sy blocks high; stencil follows depth.
// Gen12 images are whole tiles, Gen7 derives the rows between them itself (target_rows). Array layers follow each other by
// aspect: all depth layers, then all stencil layers.

#include "render.h"
#include "core/mem.h"

namespace fb::INTEL_NS {

namespace {

namespace P = gpu::pipe;

uint32_t align(uint32_t v, uint32_t a) { return (v + a - 1) / a * a; }

struct MsImage {
    uint32_t pitch = 0, rows = 0;
    bool w_tiled = false;
    uint64_t bytes(uint32_t n) const { // whole tiles for n images, see create_tiled()
        return uint64_t{pitch} * (w_tiled ? align(rows * n, 64) / 2 : align(rows * n, 32));
    }
};

// log2 of the interleaved samples per pixel in x and y (isl_msaa_interleaved_scale_px_to_sa)
void zs_log2(uint32_t samples, uint32_t l[2]) {
    const auto n = static_cast<uint32_t>(__builtin_ctz(samples));
    l[0] = (n + 1) / 2, l[1] = n / 2;
}

// One sample of a colour image, all samples of a depth or stencil image
MsImage image(const Device& d, uint32_t w, uint32_t h, uint32_t samples, ShadowKind kind, uint32_t bytes) {
    if (kind != ShadowKind::kColor) {
        uint32_t l[2];
        zs_log2(samples, l);
        w = align(w, 2) << l[0], h = align(h, 2) << l[1];
    }
    const bool wt = kStencilW && kind == ShadowKind::kStencil;
    return {wt ? align(w, 64) * 2 : align(w * bytes, 128), target_rows(d, kind, h), wt};
}

uint64_t texture_bytes(const Device& d, P::PipeFmt f, uint32_t w, uint32_t h, uint32_t layers, uint32_t samples) {
    Aspect a;
    if (P::fmt_info(f).kind != P::kDepth)
        return fmt_render(f) ? image(d, w, h, samples, ShadowKind::kColor, P::fmt_info(f).bytes).bytes(samples * layers) : 0;
    if (!aspect(f, ShadowKind::kDepth, a)) return 0;
    const uint64_t depth = image(d, w, h, samples, ShadowKind::kDepth, a.bytes).bytes(layers);
    return depth + (aspect(f, ShadowKind::kStencil, a) ? image(d, w, h, samples, ShadowKind::kStencil, a.bytes).bytes(layers) : 0);
}

// Single-sampled view of one sample of a colour surface
HwSurf slice(const HwSurf& s, uint32_t i) {
    HwSurf h = s;
    h.samples = 1, h.layer *= s.samples;
    h = layer_of(h, i);
    h.qpitch = 0, h.bytes = 0;
    return h;
}

// Destination pixels p0 .. p1 - 1 of one axis, read from scale * p + offset
struct Axis {
    int64_t p0, p1, offset;
    int32_t scale;
    Axis(int32_t d0, int32_t d1, int32_t s0, int32_t s1, uint32_t clip, uint32_t clipn, uint32_t dlim, uint32_t slim) {
        const bool mirror = int64_t{d1} - d0 != int64_t{s1} - s0;
        scale = mirror ? -1 : 1, offset = mirror ? int64_t{s0} + d0 - 1 : int64_t{s0} - d0;
        p0 = d0 < d1 ? d0 : d1, p1 = d0 < d1 ? d1 : d0;
        auto lo = [&](int64_t v) { p0 = p0 > v ? p0 : v; };
        auto hi = [&](int64_t v) { p1 = p1 < v ? p1 : v; };
        lo(clip), hi(int64_t{clip} + clipn), hi(dlim);
        if (mirror) lo(offset - slim + 1), hi(offset + 1);
        else lo(-offset), hi(slim - offset);
    }
    bool empty() const { return p0 >= p1; }
    uint32_t at() const { return static_cast<uint32_t>(p0); }
    uint32_t size() const { return static_cast<uint32_t>(p1 - p0); }
    uint32_t src() const { return static_cast<uint32_t>(scale > 0 ? p0 + offset : offset - p1 + 1); } // lowest source pixel
};

bool zs_aspect_blit(Device& d, const P::Surface& dst, const P::Surface& src, ShadowKind kind, const Axis& x, const Axis& y) {
    Aspect da, sa;
    if (!aspect(dst.fmt, kind, da) || !aspect(src.fmt, kind, sa) || da.hw != sa.hw) return false;
    ZsCopy c;
    const bool both = hw_caps(d).zs_combined && has_stencil(dst);
    if (both) c.mask = da.mask;
    if (hw_caps(d).zs_combined && da.channel != sa.channel) return false;
    if (!target_aspect(d, dst.fmt, kind, da) || !target_aspect(d, src.fmt, kind, sa)) return false;
    c.r = {x.at(), y.at(), x.size(), y.size()};
    const bool full = !both && c.r.w == dst.width && c.r.h == dst.height;
    if (!zs_target(d, src, kind, false, false, c.src) || !zs_target(d, dst, kind, true, full, c.dst)) return false;
    zs_log2(dst.samples, c.dl), zs_log2(src.samples, c.sl);
    c.scale[0] = x.scale, c.scale[1] = y.scale;
    c.offset[0] = static_cast<int32_t>(x.offset), c.offset[1] = static_cast<int32_t>(y.offset);
    auto texels = [](HwSurf& s, const uint32_t l[2], uint32_t view) { // as the single-sampled UINT surface it is in memory
        s.format = view, s.integer = true, s.interleaved = false;
        if (s.samples > 1) s.width = align(s.width, 2) << l[0], s.height = align(s.height, 2) << l[1], s.samples = 1, s.bytes = 0;
    };
    texels(c.dst, c.dl, da.view), texels(c.src, c.sl, sa.view);
    return rect_copy_zs(d, c);
}

} // namespace

uint64_t ms_tex_size(const Device& d, const P::Texture& t) {
    if (t.samples < 2 || !(hw_caps(d).samples & t.samples) || t.depth * t.samples > hw_caps(d).max_layers)
        return 0; // the surface state counts slices
    return texture_bytes(d, t.fmt, t.width, t.height, t.depth, t.samples);
}

bool ms_tex_surface(const Device& d, const P::Texture& t, HwSurf& out) {
    const bool color = P::fmt_info(t.fmt).kind != P::kDepth;
    Aspect a;
    if (!aspect(t.fmt, color ? ShadowKind::kColor : ShadowKind::kDepth, a)) return false;
    const MsImage m = image(d, t.width, t.height, t.samples, color ? ShadowKind::kColor : ShadowKind::kDepth, a.bytes);
    out.addr = pool_gtt(d) + t.mem.vram, out.bytes = t.mem.size;
    // the depth of a packed 64-bit format is an R32_FLOAT surface of its own here
    out.format = fmt_tex(t.fmt == P::PipeFmt::kZ32FloatS8X24Uint ? P::PipeFmt::kZ32Float : t.fmt);
    out.pitch = m.pitch, out.qpitch = m.rows, out.samples = t.samples, out.interleaved = !color, out.tiled_y = true;
    out.mip_rows = !color;
    return true;
}

bool ms_target(const Device& d, const P::Surface& s, ShadowKind kind, HwSurf& out) {
    Aspect a;
    if (!aspect(s.fmt, kind, a)) return false;
    const bool color = kind == ShadowKind::kColor;
    const MsImage m = image(d, s.width, s.height, s.samples, kind, a.bytes);
    out = HwSurf{};
    out.addr = pool_gtt(d) + s.mem.vram;
    if (kind == ShadowKind::kStencil) {
        Aspect z;
        if (!aspect(s.fmt, ShadowKind::kDepth, z)) return false;
        out.addr += image(d, s.width, s.height, s.samples, ShadowKind::kDepth, z.bytes).bytes(s.depth);
    }
    out.format = color ? fmt_tex(s.fmt) : a.hw, out.integer = color && P::fmt_is_integer(s.fmt);
    out.width = s.width, out.height = s.height, out.pitch = m.pitch, out.qpitch = m.rows;
    out.samples = s.samples, out.tiled_y = true, out.w_tiled = m.w_tiled, out.interleaved = out.mip_rows = !color;
    out = layer_of(out, s.layer);
    if (!color && s.layers == 1 && !out.layer) out.qpitch = 0;
    out.bytes = m.bytes((color ? s.samples : 1) * (out.layer + s.layers)), out.depth = s.layers;
    return true;
}

bool ms_clear_color(Device& d, const P::Surface& s, const P::Rect& r, const uint32_t c[4], uint8_t mask) {
    HwSurf t;
    if (!ms_target(d, s, ShadowKind::kColor, t)) return false;
    for (uint32_t i = 0; i < s.samples * s.layers; ++i)
        if (!rect_clear_color(d, slice(t, i), r, c, mask)) return false;
    return true;
}

// Blits of multisampled surfaces, and of one aspect of a packed depth/stencil surface; the others are left to blit_hook.
bool blit_region(Device& d, const P::Surface& dst, const P::Surface& src, const P::Blit& b) {
    const uint32_t zs = b.mask & (abi::kPipeBlitDepth | abi::kPipeBlitStencil);
    const bool ms = dst.samples > 1 || src.samples > 1;
    if (!P::unscaled(b)) return false;
    if (!ms && (!zs || dst.mem.vram == src.mem.vram ||
                zs == (abi::kPipeBlitDepth | (has_stencil(dst) ? abi::kPipeBlitStencil : 0u))))
        return false;
    const Axis x(b.dst[0], b.dst[2], b.src[0], b.src[2], b.clip.x, b.clip.w, dst.width, src.width);
    const Axis y(b.dst[1], b.dst[3], b.src[1], b.src[3], b.clip.y, b.clip.h, dst.height, src.height);
    if (x.empty() || y.empty()) return true;
    if (zs)
        return (!(zs & abi::kPipeBlitDepth) || zs_aspect_blit(d, dst, src, ShadowKind::kDepth, x, y)) &&
               (!(zs & abi::kPipeBlitStencil) || zs_aspect_blit(d, dst, src, ShadowKind::kStencil, x, y));

    const P::Rect dr{x.at(), y.at(), x.size(), y.size()}, sr{x.src(), y.src(), x.size(), y.size()};
    const bool mx = x.scale < 0, my = y.scale < 0, integer = P::fmt_is_integer(src.fmt);
    if (integer != P::fmt_is_integer(dst.fmt)) return false;
    HwSurf to, from;
    if (!color_target(d, dst, false, to)) return false;
    if (src.samples > 1 ? !ms_target(d, src, ShadowKind::kColor, from) : !color_source(d, src, from)) return false;
    if (dst.samples == 1 && !integer) {
        if (!rect_resolve(d, to, dr, from, src.samples, sr, mx, my)) return false;
        shadows_gpu_wrote(d, dst.mem);
        return true;
    }
    Aspect raw;
    const bool same = dst.fmt == src.fmt && aspect(dst.fmt, ShadowKind::kColor, raw);
    if (same) to.format = from.format = raw.view, to.integer = from.integer = true;
    for (uint32_t i = 0; i < dst.samples; ++i)
        if (!rect_blit(d, dst.samples > 1 ? slice(to, i) : to, dr, src.samples > 1 ? slice(from, i) : from, sr,
                       abi::PipeFilter::kNearest, to.integer, mx, my))
            return false;
    if (dst.samples == 1) shadows_gpu_wrote(d, dst.mem);
    return true;
}

} // namespace fb::INTEL_NS
