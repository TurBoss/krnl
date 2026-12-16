// Intel Xe (DG1) surface shadows: Y-tiled colour, depth and stencil buffers, Intel 2D mip layout copies of linear textures
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// gpu-srv keeps every surface in its tightly packed linear layout (the software pipe reads and writes it).
// The 3D pipeline needs Y-tiled depth and separate stencil buffers, and mipmapped, arrayed, cube and 3D textures in the Intel 2D
// layout, so the driver keeps shadow copies, converted by RCS texel copy draws (rect_copies):
//  - texture shadows are only read by the GPU: a write to the source marks them stale, and they are
//    refreshed before the next draw samples them;
//  - depth and stencil shadows are written by draws and clears: the linear texels are then stale and are
//    written back before anything else reads or writes the source (CPU, software pipe, sampling, copies);
//  - colour targets draw several times faster into Y tiles. A full clear starts a tiled shadow, so texels are never
//    uploaded; blits, sampling and pixel reads use it directly. The first write back ends it until the next full clear.
// UNVERIFIED: shadow level / slice render targets assume linear surfaces accept any 64-byte aligned base address.

#include "render.h"
#include "core/mem.h"
#include "core/util/sw_fmt.h"

namespace fb::xe {

namespace {

namespace P = gpu::pipe;

bool overlaps(const P::Mem& a, const P::Mem& b) { return a.vram < b.vram + b.size && b.vram < a.vram + a.size; }

uint32_t minify(uint32_t v, uint32_t l) { return v >> l ? v >> l : 1; }
uint32_t align(uint32_t v, uint32_t a) { return (v + a - 1) / a * a; }

uint64_t pool_va(const Device& d, uint64_t vram) { return d.scanout.gtt + vram; }

} // namespace

bool aspect(P::PipeFmt f, ShadowKind kind, Aspect& o) {
    constexpr uint32_t kRgba8Uint = 203;
    o = Aspect{};
    if (kind == ShadowKind::kColor) {
        o.bytes = P::fmt_info(f).bytes, o.view = o.linear = fmt_uint_alias(o.bytes);
        return o.view != kNoSurfaceFormat;
    }
    if (kind == ShadowKind::kStencil) {
        if (!P::fmt_has_stencil(f)) return false;
        o.bytes = 1, o.view = fmt_uint_alias(1), o.linear = kRgba8Uint, o.mask = 0x8, o.channel = 3;
        if (f == P::PipeFmt::kZ32FloatS8X24Uint) o.linear = fmt_uint_alias(8), o.mask = 0x2, o.channel = 1;
        return true;
    }
    switch (f) {
    case P::PipeFmt::kZ16Unorm: o.hw = 5, o.bytes = 2, o.view = o.linear = fmt_uint_alias(2); return true; // D16_UNORM
    case P::PipeFmt::kZ32Float: o.hw = 1, o.bytes = 4, o.view = o.linear = fmt_uint_alias(4); return true; // D32_FLOAT
    case P::PipeFmt::kZ32FloatS8X24Uint: // D32_FLOAT
        o.hw = 1, o.bytes = 4, o.view = fmt_uint_alias(4), o.linear = fmt_uint_alias(8), o.mask = 0x1;
        return true;
    case P::PipeFmt::kZ24UnormS8Uint: // D24_UNORM_X8_UINT
        o.hw = 3, o.bytes = 4, o.view = o.linear = kRgba8Uint, o.mask = 0x7;
        return true;
    default: return false;
    }
}

namespace {

uint32_t layer_count(const P::Texture& t) { return t.target == abi::PipeTexTarget::k3D ? 1 : (t.depth ? t.depth : 1); }

// Intel GFX4_2D layout (isl.c isl_calc_phys_slice0_extent_sa_gfx4_2d, get_image_offset_sa_gfx4_2d) with
// HALIGN_4 / VALIGN_4 in elements (isl_gfx9_choose_image_alignment_el, aux disabled, linear).
struct Layout {
    uint32_t bw = 1, bpb = 0; // block width in pixels, bytes per element
    uint32_t pitch = 0;       // bytes
    uint32_t qpitch_px = 0;   // pixel rows between array slices
    uint64_t bytes = 0;
};

bool is_1d(const P::Texture& t) { return t.target == abi::PipeTexTarget::k1D || t.target == abi::PipeTexTarget::k1DArray; }

uint32_t aw(const P::Texture& t, const Layout& y, uint32_t l) { return align(minify(t.width, l), 4 * y.bw); }
uint32_t ah(const P::Texture& t, const Layout& y, uint32_t l) { return align(minify(t.height, l), 4 * y.bw); }

Layout layout(const P::Texture& t) {
    Layout y;
    const P::FmtInfo& fi = P::fmt_info(t.fmt);
    y.bw = fi.compressed ? 4 : 1, y.bpb = fi.bytes;
    uint32_t sw = t.width, sh = t.height;
    if (is_1d(t)) { // GFX9_1D: levels side by side, aligned to 64 elements, QPitch in elements (isl_get_qpitch)
        for (uint32_t l = 0; l < t.levels; ++l) y.qpitch_px += align(minify(t.width, l), 64);
        y.pitch = y.qpitch_px * y.bpb, y.bytes = uint64_t{y.pitch} * layer_count(t);
        return y;
    }
    if (t.levels > 1) {
        const uint32_t bottom = aw(t, y, 1) + (t.levels > 2 ? aw(t, y, 2) : 0);
        uint32_t right = ah(t, y, 0);
        for (uint32_t l = 2; l < t.levels; ++l) right += ah(t, y, l);
        const uint32_t left = ah(t, y, 0) + ah(t, y, 1);
        sw = aw(t, y, 0) > bottom ? aw(t, y, 0) : bottom;
        sh = left > right ? left : right;
    }
    y.qpitch_px = align(sh, 4 * y.bw);
    y.pitch = align((sw + y.bw - 1) / y.bw * y.bpb, 64);
    const uint32_t slices = t.target == abi::PipeTexTarget::k3D ? t.depth : layer_count(t);
    y.bytes = uint64_t{y.pitch} * (y.qpitch_px / y.bw) * slices;
    return y;
}

uint64_t image_offset(const P::Texture& t, const Layout& y, uint32_t l, uint32_t z) {
    uint32_t x = 0, row = z * y.qpitch_px;
    if (is_1d(t)) {
        for (uint32_t k = 0; k < l; ++k) x += align(minify(t.width, k), 64);
        return uint64_t{z} * y.pitch + uint64_t{x} * y.bpb;
    }
    for (uint32_t k = 0; k < l; ++k) {
        if (k == 1) x += aw(t, y, 1);
        else row += ah(t, y, k);
    }
    return uint64_t{row / y.bw} * y.pitch + uint64_t{x / y.bw} * y.bpb;
}

void shadow_free(Device& d, Shadow* s) {
    if (!s) return;
    (void)render_idle(d);
    if (s->mem) lmem_free(d, s->mem);
    gpu::destroy(s);
}

void forget(Device& d, size_t k) {
    Render& r = *d.r3d;
    shadow_free(d, r.shadows[k]);
    r.shadows[k] = r.shadows.back();
    r.shadows.pop();
}

HwSurf linear_view(const Device& d, const Shadow& s, const Aspect& a, uint32_t layer) {
    HwSurf h;
    h.addr = pool_va(d, s.src.vram) + layer * s.layer_stride, h.format = a.linear, h.integer = true;
    h.width = s.width, h.height = s.height, h.pitch = s.src_pitch;
    return h;
}

HwSurf tiled_view(const Shadow& s, const Aspect& a) {
    HwSurf h;
    h.addr = s.mem.gtt, h.format = a.view, h.integer = true, h.tiled_y = true;
    h.width = s.width, h.height = s.height, h.pitch = s.pitch;
    if (s.layers > 1) h.depth = s.layers, h.qpitch = s.qpitch;
    return h;
}

// All layers of a target between its linear texels, of which a shadow has some channels, and the Y tiles
bool copy_target(Device& d, const Shadow& s, bool upload) {
    Aspect a;
    if (!aspect(s.fmt, s.kind, a)) return false;
    bool blt = s.kind == ShadowKind::kColor && d.blt_tiled;
    const HwSurf all = tiled_view(s, a);
    gpu::Vec<CopyRect> list;
    for (uint32_t l = 0; l < s.layers; ++l) {
        const HwSurf linear = linear_view(d, s, a, l), tiled = layer_of(all, l);
        const BltSurf bl{linear.addr, linear.pitch}, bt{tiled.addr, tiled.pitch, true};
        if (blt && (blt = blt_copy(d, a.bytes, upload ? bt : bl, 0, 0, upload ? bl : bt, 0, 0, s.width, s.height))) continue;
        CopyRect c;
        c.dst = upload ? tiled : linear, c.src = upload ? linear : tiled;
        if (upload) c.src.swizzle[0] = static_cast<uint8_t>(4 + a.channel); // SCS_RED ..
        else if (a.channel) c.src.swizzle[a.channel] = 4;
        c.w = s.width, c.h = s.height;
        if (!upload) c.mask = a.mask;
        if (!list.push(c)) return false;
    }
    return list.empty() || rect_copies(d, list.data(), static_cast<uint32_t>(list.size()));
}

// Y-tiled shadow -> its channels of the linear texels.
bool resolve(Device& d, Shadow& s) {
    if (s.src_valid) return true;
    if (!copy_target(d, s, false)) return false;
    s.src_valid = true;
    if (s.kind == ShadowKind::kColor && s.layers == 1) s.shadow_valid = false; // linear until the next full clear
    for (Shadow* t : d.r3d->shadows)
        if ((t->kind == ShadowKind::kTexture || t->kind == ShadowKind::kColor || t->kind == s.kind) && t != &s && t->src_valid &&
            overlaps(t->src, s.src))
            t->shadow_valid = false;
    return true;
}

bool upload_target(Device& d, Shadow& s) { return s.shadow_valid = copy_target(d, s, true); }

// Linear texture levels / layers -> Intel layout.
bool upload_tex(Device& d, Shadow& s, const P::Texture& t) {
    const Layout y = layout(t);
    const P::FmtInfo& fi = P::fmt_info(t.fmt);
    const uint32_t uf = fmt_uint_alias(fi.bytes);
    gpu::Vec<CopyRect> list;
    for (uint32_t l = 0; l < t.levels; ++l) {
        const uint32_t w = (minify(t.width, l) + y.bw - 1) / y.bw, h = (minify(t.height, l) + y.bw - 1) / y.bw;
        const uint32_t n = t.target == abi::PipeTexTarget::k3D ? minify(t.depth, l) : layer_count(t);
        for (uint32_t z = 0; z < n; ++z) {
            CopyRect c;
            c.src.addr = pool_va(d, t.mem.vram + P::linear_offset(t, l, z));
            c.src.format = uf, c.src.integer = true, c.src.width = w, c.src.height = h, c.src.pitch = w * fi.bytes;
            c.dst = c.src;
            c.dst.addr = s.mem.gtt + image_offset(t, y, l, z), c.dst.pitch = is_1d(t) ? align(w * y.bpb, 64) : y.pitch;
            c.w = w, c.h = h;
            if (!list.push(c)) return false;
        }
    }
    if (!rect_copies(d, list.data(), static_cast<uint32_t>(list.size()))) return false;
    s.shadow_valid = true;
    return true;
}

// Releases the least recently used shadow the current draw does not use; false when there is none.
bool evict(Device& d, bool pooled = false) {
    Render& r = *d.r3d;
    size_t victim = r.shadows.size();
    for (size_t k = 0; k < r.shadows.size(); ++k)
        if (r.shadows[k]->last_use != r.serial && (!pooled || r.shadows[k]->mem.pooled) &&
            (victim == r.shadows.size() || r.shadows[k]->last_use < r.shadows[victim]->last_use))
            victim = k;
    if (victim == r.shadows.size() || !resolve(d, *r.shadows[victim])) return false;
    forget(d, victim);
    return true;
}

Mem pool_alloc(Device& d, uint64_t bytes) {
    Mem m;
    uint64_t off = 0;
    bytes = (bytes + kPage - 1) & ~uint64_t{kPage - 1};
    if (!d.base.vram_take || !d.base.vram_take(&d.base, bytes, bytes >= kBigPage ? kBigPage : kPage, off)) return m;
    m.lmem = d.scanout.lmem + off, m.gtt = d.scanout.gtt + off, m.size = bytes, m.pooled = true;
    return m;
}

Shadow* create(Device& d, const P::Mem& src, uint64_t bytes) {
    Render& r = *d.r3d;
    Mem m = driver_alloc(d, bytes);
    if (!m) return nullptr;
    auto* s = gpu::make<Shadow>();
    if (!s || !r.shadows.push(s)) {
        lmem_free(d, m);
        gpu::destroy(s);
        return nullptr;
    }
    s->src = src, s->mem = m;
    return s;
}

Shadow* find(Device& d, uint64_t vram, ShadowKind kind) {
    for (Shadow* s : d.r3d->shadows)
        if (s->src.vram == vram && s->kind == kind) return s;
    return nullptr;
}

void drop(Device& d, Shadow* s) {
    Render& r = *d.r3d;
    for (size_t k = 0; k < r.shadows.size(); ++k)
        if (r.shadows[k] == s) return forget(d, k);
}

// Writes the shadows overlapping m back into linear memory.
bool resolve_range(Device& d, const P::Mem& m, const Shadow* except = nullptr) {
    for (Shadow* s : d.r3d->shadows)
        if (s != except && !s->src_valid && overlaps(s->src, m) && !resolve(d, *s)) return false;
    return true;
}

// The same for one kind: other surfaces may hold some of the layers of m
bool resolve_kind(Device& d, const P::Mem& m, ShadowKind kind, const Shadow* except) {
    for (Shadow* s : d.r3d->shadows)
        if (s != except && s->kind == kind && !s->src_valid && overlaps(s->src, m) && !resolve(d, *s)) return false;
    return true;
}

// Is s the shadow of z?
bool same_target(const Shadow& s, const P::Surface& z) {
    return s.width == z.width && s.height == z.height && s.src_pitch == z.pitch && s.layers == z.layers &&
           (z.layers == 1 || s.layer_stride == z.layer_stride);
}

// The size of one Y tile is 128 bytes x 32 rows (isl_tiled_memcpy.c); the pitch is a multiple of 128.
Shadow* create_tiled(Device& d, const P::Surface& z, ShadowKind kind, uint32_t bytes) {
    const uint32_t pitch = align(z.width * bytes, 128), rows = align(z.height, 32);
    Shadow* s = create(d, z.mem, uint64_t{pitch} * rows * z.layers);
    if (!s) return nullptr;
    s->fmt = z.fmt, s->width = z.width, s->height = z.height, s->src_pitch = z.pitch;
    s->pitch = pitch, s->kind = kind;
    s->layers = z.layers, s->layer_stride = z.layer_stride, s->qpitch = rows;
    return s;
}

// Small targets gain nothing, and the display shows linear texels as they are drawn.
bool worth_tiling(const Device& d, const P::Surface& s) {
    constexpr uint64_t kMinTexels = 128 * 128;
    return uint64_t{s.width} * s.height >= kMinTexels && s.width <= 16384 && s.height <= 16384 &&
           !overlaps(s.mem, P::Mem{d.shown, d.base.fb_bytes});
}

// The colour shadow that holds the current texels of a surface at vram with this geometry
Shadow* current_color(Device& d, uint64_t vram, uint32_t pitch, uint32_t bytes) {
    Shadow* s = find(d, vram, ShadowKind::kColor);
    return s && s->shadow_valid && s->src_pitch == pitch && P::fmt_info(s->fmt).bytes == bytes ? s : nullptr;
}

bool needs_shadow(const P::Texture& t) {
    return t.levels > 1 || layer_count(t) > 1 || t.target == abi::PipeTexTarget::k3D ||
           t.target == abi::PipeTexTarget::kCube || t.target == abi::PipeTexTarget::kCubeArray ||
           t.target == abi::PipeTexTarget::k2DArray || t.target == abi::PipeTexTarget::k1DArray;
}

// PipeTexture swizzle selector -> RENDER_SURFACE_STATE shader channel select (SCS_ZERO 0, ONE 1, RED 4 ..)
uint8_t scs(uint8_t sel) { return sel < 4 ? static_cast<uint8_t>(4 + sel) : sel == abi::kPipeSwz0 ? 0 : 1; }

} // namespace

bool vram_reclaim(Device& d) {
    ++d.r3d->serial;
    return evict(d, true);
}

// Mapped memory from the driver's LMEM share or the pool; surface copies make room when both are full.
Mem driver_alloc(Device& d, uint64_t bytes, bool cpu_visible) {
    for (;;) {
        // The driver's share of the CPU-visible window is small and serves the objects that stay
        if (cpu_visible || bytes < kBigPage || d.lmem_end > d.lmem_bar) {
            Mem m = lmem_alloc(d, bytes, kPage, cpu_visible);
            if (m && ggtt_map(d, m)) return m;
            if (m) lmem_free(d, m);
        }
        if (Mem m = pool_alloc(d, bytes)) return m;
        if (!evict(d)) {
            d.log("render: no LMEM left, bytes ", bytes);
            return Mem{};
        }
    }
}

bool has_stencil(const P::Surface& zs) { return P::fmt_has_stencil(zs.fmt); }

bool depth_supported(Device& d, const P::Surface& zs) {
    Aspect a;
    if (!d.r3d) return no(d, "no render engine");
    if (!aspect(zs.fmt, ShadowKind::kDepth, a)) return no(d, "depth target format", pipe_ev(zs.fmt));
    return ((zs.pitch || zs.samples > 1) && zs.width && zs.height && zs.width <= 16384 && zs.height <= 16384) ||
           no(d, "depth target pitch or size");
}

bool tex_supported(Device& d, const P::Texture& t) {
    if (fmt_tex(t.fmt) == kNoSurfaceFormat) return no(d, "texture format", pipe_ev(t.fmt));
    if (t.target == abi::PipeTexTarget::kBuffer)
        return (t.width && t.width <= kMaxTexelBuffer && !P::fmt_info(t.fmt).compressed && !(t.mem.vram % P::fmt_info(t.fmt).bytes)) ||
               no(d, "buffer texture range", t.width);
    if (!t.width || !t.height || t.width > 16384 || t.height > 16384) return no(d, "texture size");
    if (is_1d(t) && (P::fmt_info(t.fmt).compressed || t.height != 1)) return no(d, "compressed or tall 1D texture", pipe_ev(t.fmt));
    if ((t.target == abi::PipeTexTarget::kCube || t.target == abi::PipeTexTarget::kCubeArray) && P::view_layers(t) % 6)
        return no(d, "cube map view layers", P::view_layers(t));
    return t.levels <= 15 || no(d, "texture levels", t.levels);
}

bool zs_target(Device& d, const P::Surface& zs, ShadowKind kind, bool write, bool discard, HwSurf& out) {
    Render& r = *d.r3d;
    Aspect a;
    if (zs.samples > 1) return ms_target(d, zs, kind, out);
    if (!aspect(zs.fmt, kind, a)) return false;
    Shadow* s = find(d, zs.mem.vram, kind);
    if (s && (s->fmt != zs.fmt || !same_target(*s, zs))) {
        if (!resolve(d, *s)) return false;
        drop(d, s);
        s = nullptr;
    }
    if (!resolve_kind(d, zs.mem, kind, s)) return false;
    if (!s) {
        s = create_tiled(d, zs, kind, a.bytes);
        if (!s) return false;
    }
    s->last_use = r.serial;
    if (discard) s->shadow_valid = true;
    if (!s->shadow_valid && !upload_target(d, *s)) return false;
    if (write) {
        s->src_valid = false;
        for (Shadow* t : r.shadows)
            if (t != s && t->kind == kind && overlaps(t->src, zs.mem)) t->shadow_valid = false;
    }
    out = tiled_view(*s, a);
    out.format = a.hw, out.integer = false;
    return true;
}

HwSurf rt_surf(const Device& d, const P::Surface& s) {
    HwSurf h;
    const P::FmtInfo& fi = P::fmt_info(s.fmt);
    h.addr = pool_va(d, s.mem.vram), h.format = fmt_tex(s.fmt), h.width = s.width, h.height = s.height;
    h.pitch = s.pitch, h.integer = fi.kind == P::kUint || fi.kind == P::kSint;
    return h;
}

Shadow* tiled_newer(Device& d, uint64_t vram, uint32_t pitch, uint32_t bytes) {
    Shadow* s = d.blt_tiled && d.bcs->ok ? current_color(d, vram, pitch, bytes) : nullptr;
    return s && !s->src_valid ? s : nullptr;
}

bool color_source(Device& d, const P::Surface& s, HwSurf& out) {
    out = rt_surf(d, s);
    Shadow* t = current_color(d, s.mem.vram, s.pitch, P::fmt_info(s.fmt).bytes);
    if (!t || s.width > t->width || s.height > t->height) return before_gpu_read(d, s.mem);
    t->last_use = d.r3d->serial;
    out.addr = t->mem.gtt, out.pitch = t->pitch, out.tiled_y = true;
    return true;
}

bool color_target(Device& d, const P::Surface& s, bool discard, HwSurf& out) {
    if (s.samples > 1) return ms_target(d, s, ShadowKind::kColor, out);
    const uint32_t bytes = P::fmt_info(s.fmt).bytes;
    Shadow* t = find(d, s.mem.vram, ShadowKind::kColor);
    const bool fits = t && same_target(*t, s) && P::fmt_info(t->fmt).bytes == bytes;
    const bool layered = s.layers > 1; // the surface state needs aligned rows between layers: always in Y tiles
    const bool tiled = (layered || worth_tiling(d, s)) && fmt_uint_alias(bytes) != kNoSurfaceFormat &&
                       (layered || discard || (fits && t->shadow_valid));
    if (layered && !tiled) return false;
    out = rt_surf(d, s);
    if (!resolve_range(d, s.mem, tiled && fits ? t : nullptr)) return false;
    if (!tiled) return true;
    if (!fits) {
        if (t) drop(d, t);
        if (!(t = create_tiled(d, s, ShadowKind::kColor, bytes))) return !layered; // no memory: linear
    }
    if (layered && !discard && !t->shadow_valid && !upload_target(d, *t)) return false;
    t->last_use = d.r3d->serial;
    t->shadow_valid = true, t->src_valid = false, t->small_reads = 0;
    out.addr = t->mem.gtt, out.pitch = t->pitch, out.tiled_y = true;
    if (layered) out.depth = t->layers, out.qpitch = t->qpitch;
    return true;
}

// Clears the Y-tiled buffers; the linear texels follow when something else needs them.
bool depth_clear(Device& d, const P::Surface& zs, const P::Rect& r, bool depth, float z, uint8_t smask, uint8_t sval) {
    if (!depth_supported(d, zs)) return false;
    ++d.r3d->serial;
    const bool full = !r.x && !r.y && r.w >= zs.width && r.h >= zs.height;
    HwSurf t;
    if (zs.samples > 1) {
        HwSurf st;
        const bool sten = smask && has_stencil(zs);
        if ((depth && !zs_target(d, zs, ShadowKind::kDepth, true, full, t)) ||
            (sten && !zs_target(d, zs, ShadowKind::kStencil, true, false, st)))
            return false;
        for (uint32_t l = 0; l < zs.layers; ++l) {
            const HwSurf tl = layer_of(t, l), sl = layer_of(st, l);
            if (!rect_clear_zs(d, depth ? &tl : nullptr, z, sten ? &sl : nullptr, smask, sval, r)) return false;
        }
        return true;
    }
    if (depth) {
        Aspect a;
        if (!aspect(zs.fmt, ShadowKind::kDepth, a) || !zs_target(d, zs, ShadowKind::kDepth, true, full, t)) return false;
        const float zc = z < 0.0f ? 0.0f : z > 1.0f ? 1.0f : z;
        uint32_t c[4] = {};
        if (zs.fmt == P::PipeFmt::kZ16Unorm) {
            c[0] = gpu::sw::unorm(zc, 65535);
        } else if (zs.fmt != P::PipeFmt::kZ24UnormS8Uint) {
            __builtin_memcpy(&c[0], &zc, 4);
        } else {
            const uint32_t v = gpu::sw::unorm24(zc);
            c[0] = v & 0xff, c[1] = v >> 8 & 0xff, c[2] = v >> 16 & 0xff;
        }
        t.format = a.view, t.integer = true;
        for (uint32_t l = 0; l < zs.layers; ++l)
            if (!rect_clear_color(d, layer_of(t, l), r, c, 0xf)) return false;
    }
    if (smask && has_stencil(zs)) {
        if (!zs_target(d, zs, ShadowKind::kStencil, true, full && smask == 0xff, t)) return false;
        for (uint32_t l = 0; l < zs.layers; ++l) {
            const HwSurf tl = layer_of(t, l);
            if (!rect_clear_zs(d, nullptr, 0, &tl, smask, sval, r)) return false;
        }
    }
    return true;
}

bool tex_surface(Device& d, const P::Texture& t, HwSurf& out) {
    Render& r = *d.r3d;
    if (!tex_supported(d, t)) return false;
    const P::FmtInfo& fi = P::fmt_info(t.fmt);
    out = HwSurf{};
    out.format = fmt_tex(t.fmt), out.integer = fi.kind == P::kUint || fi.kind == P::kSint;
    out.width = t.width, out.height = t.height;
    for (uint32_t k = 0; k < 4; ++k) out.swizzle[k] = scs(t.swizzle[k]);
    if (t.target == abi::PipeTexTarget::kBuffer) {
        out.type = kSurftypeBuffer, out.pitch = fi.bytes, out.bytes = uint64_t{t.width} * fi.bytes;
        out.addr = pool_va(d, t.mem.vram);
        return before_gpu_read(d, t.mem);
    }
    const uint32_t top = t.max_level < t.levels - 1 ? t.max_level : t.levels - 1;
    out.min_lod = t.base_level < t.levels ? t.base_level : t.levels - 1;
    out.levels = top >= out.min_lod ? top - out.min_lod + 1 : 1;
    switch (t.target) {
    case abi::PipeTexTarget::k1D:
    case abi::PipeTexTarget::k1DArray: out.type = kSurftype1D; break;
    case abi::PipeTexTarget::k3D: out.type = kSurftype3D; break;
    case abi::PipeTexTarget::kCube:
    case abi::PipeTexTarget::kCubeArray: out.type = kSurftypeCube; break;
    default: out.type = kSurftype2D; break;
    }
    if (t.samples > 1) return out.depth = P::view_layers(t), out.layer = t.first_layer, ms_tex_surface(d, t, out);
    const bool is3d = t.target == abi::PipeTexTarget::k3D;
    out.depth = P::view_layers(t) ? P::view_layers(t) : 1;
    out.layer = is3d ? 0 : t.first_layer;
    const uint32_t dim = is3d ? 3 : is_1d(t) ? 1 : 2; // views of one texture share its shadow
    if (!needs_shadow(t)) {
        out.addr = pool_va(d, t.mem.vram);
        out.pitch = (t.width + (fi.compressed ? 3 : 0)) / (fi.compressed ? 4 : 1) * fi.bytes;
        if (t.pitch) out.pitch = t.pitch;
        out.levels = 1, out.min_lod = 0;
        Shadow* c = fi.compressed || is_1d(t) ? nullptr : current_color(d, t.mem.vram, out.pitch, fi.bytes);
        if (!c || t.width > c->width || t.height > c->height) return before_gpu_read(d, t.mem);
        c->last_use = r.serial;
        out.addr = c->mem.gtt, out.pitch = c->pitch, out.tiled_y = true;
        return true;
    }
    if (!before_gpu_read(d, t.mem)) return false;
    Shadow* s = find(d, t.mem.vram, ShadowKind::kTexture);
    if (s && (!P::fmt_view_ok(s->fmt, t.fmt) || s->width != t.width || s->height != t.height || s->depth != t.depth ||
              s->levels != t.levels || s->dim != dim || s->serial != t.serial)) {
        drop(d, s);
        s = nullptr;
    }
    const Layout y = layout(t);
    if (!s) {
        s = create(d, t.mem, y.bytes);
        if (!s) return false;
        s->fmt = t.fmt, s->width = t.width, s->height = t.height, s->depth = t.depth, s->levels = t.levels;
        s->dim = dim, s->serial = t.serial, s->pitch = y.pitch;
    }
    s->last_use = r.serial;
    if (!s->shadow_valid && !upload_tex(d, *s, t)) return false;
    out.addr = s->mem.gtt, out.pitch = y.pitch, out.qpitch = y.qpitch_px / y.bw;
    return true;
}

// Shadows newer than their linear texels are the ones just written: every write resolves the others first.
void shadows_gpu_wrote(Device& d, const P::Mem& m) {
    for (Shadow* s : d.r3d->shadows)
        if (s->src_valid && overlaps(s->src, m)) s->shadow_valid = false;
}

void shadows_free(Device& d, const P::Mem& m) {
    Render& r = *d.r3d;
    for (size_t k = r.shadows.size(); k-- > 0;)
        if (overlaps(r.shadows[k]->src, m)) forget(d, k);
    for (size_t k = r.stream_pos.size(); k-- > 0;) {
        const uint64_t start = pool_va(d, m.vram);
        if (r.stream_pos[k].start >= start + m.size || r.stream_pos[k].end <= start) continue;
        (void)r.qfree.push(r.stream_pos[k].pos);
        r.stream_pos[k] = r.stream_pos.back();
        r.stream_pos.pop();
    }
}

bool before_gpu_read(Device& d, const P::Mem& m) { return resolve_range(d, m); }

bool before_gpu_write(Device& d, const P::Mem& m) { return resolve_range(d, m); }

bool before_cpu_access(Device& d, const P::Mem& m, bool write) {
    if (!resolve_range(d, m)) return false;
    if (write) shadows_gpu_wrote(d, m);
    return true;
}

// The CPU (software pipe, mapped BOs) may touch any surface afterwards: all shadows become stale.
bool shadows_to_linear(Device& d) {
    if (!d.r3d) return true;
    bool ok = true;
    for (Shadow* s : d.r3d->shadows) {
        if (!s->src_valid) ok &= resolve(d, *s);
        s->shadow_valid = false;
    }
    return ok;
}

} // namespace fb::xe
