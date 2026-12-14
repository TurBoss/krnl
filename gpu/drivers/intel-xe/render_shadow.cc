// Intel Xe (DG1) surface shadows: Y-tiled depth buffers and Intel 2D mip layout copies of linear pipe textures
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// gpu-srv keeps every surface in its tightly packed linear layout (the software pipe reads and writes it).
// The 3D pipeline needs Y-tiled depth buffers, and mipmapped, arrayed, cube and 3D textures in the Intel 2D
// layout, so the driver keeps shadow copies, converted by RCS texel copy draws (rect_copies):
//  - texture shadows are only read by the GPU: a write to the source marks them stale, and they are
//    refreshed before the next draw samples them;
//  - depth shadows are written by draws: the linear depth is then stale and is written back before anything
//    else reads or writes the source (CPU, software pipe, sampling, copies, clears).
// UNVERIFIED: depth copies assume colour and depth views share the legacy Y-tile layout (as Mesa blorp does), and
// shadow level / slice render targets assume linear surfaces accept any 64-byte aligned base address.

#include "render.h"
#include "core/mem.h"
#include "core/util/sw_fmt.h"

namespace fb::xe {

namespace {

namespace P = gpu::pipe;

// LMEM kept in shadows before the least recently used ones are released.
constexpr uint64_t kShadowBudget = 256ull << 20;

bool overlaps(const P::Mem& a, const P::Mem& b) { return a.vram < b.vram + b.size && b.vram < a.vram + a.size; }

uint32_t minify(uint32_t v, uint32_t l) { return v >> l ? v >> l : 1; }
uint32_t align(uint32_t v, uint32_t a) { return (v + a - 1) / a * a; }

uint64_t pool_va(const Device& d, uint64_t vram) { return d.scanout.gtt + vram; }

// Depth formats: 3DSTATE_DEPTH_BUFFER format and the same-size UINT view of their texels.
struct DepthFmt {
    uint32_t hw, bytes, uint_fmt;
};
bool depth_fmt(P::PipeFmt f, DepthFmt& o) {
    switch (f) {
    case P::PipeFmt::kZ16Unorm: o = {5, 2, fmt_uint_alias(2)}; return true;  // D16_UNORM
    case P::PipeFmt::kZ24UnormS8Uint: o = {3, 4, 203}; return true;          // D24_UNORM_X8_UINT, R8G8B8A8_UINT
    case P::PipeFmt::kZ32Float: o = {1, 4, fmt_uint_alias(4)}; return true;  // D32_FLOAT
    default: return false;
    }
}

uint32_t layer_count(const P::Texture& t) { return t.target == abi::PipeTexTarget::k3D ? 1 : (t.depth ? t.depth : 1); }

// Intel GFX4_2D layout (isl.c isl_calc_phys_slice0_extent_sa_gfx4_2d, get_image_offset_sa_gfx4_2d) with
// HALIGN_4 / VALIGN_4 in elements (isl_gfx9_choose_image_alignment_el, aux disabled, linear).
struct Layout {
    uint32_t bw = 1, bpb = 0; // block width in pixels, bytes per element
    uint32_t pitch = 0;       // bytes
    uint32_t qpitch_px = 0;   // pixel rows between array slices
    uint64_t bytes = 0;
};

uint32_t aw(const P::Texture& t, const Layout& y, uint32_t l) { return align(minify(t.width, l), 4 * y.bw); }
uint32_t ah(const P::Texture& t, const Layout& y, uint32_t l) { return align(minify(t.height, l), 4 * y.bw); }

Layout layout(const P::Texture& t) {
    Layout y;
    const P::FmtInfo& fi = P::fmt_info(t.fmt);
    y.bw = fi.compressed ? 4 : 1, y.bpb = fi.bytes;
    uint32_t sw = t.width, sh = t.height;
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
    for (uint32_t k = 0; k < l; ++k) {
        if (k == 1) x += aw(t, y, 1);
        else row += ah(t, y, k);
    }
    return uint64_t{row / y.bw} * y.pitch + uint64_t{x / y.bw} * y.bpb;
}

uint64_t total(const Render& r) {
    uint64_t n = 0;
    for (const Shadow* s : r.shadows) n += s->mem.size;
    return n;
}

void shadow_free(Device& d, Shadow* s) {
    if (!s) return;
    (void)engine_idle(*d.rcs);
    if (s->mem) lmem_free(d, s->mem);
    gpu::destroy(s);
}

void forget(Device& d, size_t k) {
    Render& r = *d.r3d;
    shadow_free(d, r.shadows[k]);
    r.shadows[k] = r.shadows.back();
    r.shadows.pop();
}

// Y-tiled depth shadow -> linear depth bits (the stencil byte of Z24S8 is kept).
bool resolve(Device& d, Shadow& s) {
    if (s.src_valid) return true;
    DepthFmt f;
    if (!depth_fmt(s.fmt, f)) return false;
    CopyRect c;
    c.dst.addr = pool_va(d, s.src.vram), c.dst.format = f.uint_fmt, c.dst.integer = true;
    c.dst.width = s.width, c.dst.height = s.height, c.dst.pitch = s.src_pitch;
    c.src = c.dst;
    c.src.addr = s.mem.gtt, c.src.pitch = s.pitch, c.src.tiled_y = true;
    c.w = s.width, c.h = s.height;
    c.mask = s.fmt == P::PipeFmt::kZ24UnormS8Uint ? 0x7 : 0xf;
    if (!rect_copies(d, &c, 1)) return false;
    s.src_valid = true;
    return true;
}

// Linear depth -> Y-tiled shadow.
bool upload_depth(Device& d, Shadow& s) {
    DepthFmt f;
    if (!depth_fmt(s.fmt, f)) return false;
    CopyRect c;
    c.src.addr = pool_va(d, s.src.vram), c.src.format = f.uint_fmt, c.src.integer = true;
    c.src.width = s.width, c.src.height = s.height, c.src.pitch = s.src_pitch;
    c.dst = c.src;
    c.dst.addr = s.mem.gtt, c.dst.pitch = s.pitch, c.dst.tiled_y = true;
    c.w = s.width, c.h = s.height;
    if (!rect_copies(d, &c, 1)) return false;
    s.shadow_valid = true;
    return true;
}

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
            c.dst.addr = s.mem.gtt + image_offset(t, y, l, z), c.dst.pitch = y.pitch;
            c.w = w, c.h = h;
            if (!list.push(c)) return false;
        }
    }
    if (!rect_copies(d, list.data(), static_cast<uint32_t>(list.size()))) return false;
    s.shadow_valid = true;
    return true;
}

// Releases least recently used shadows (never the ones used by the current draw) above the budget.
bool make_room(Device& d, uint64_t need) {
    Render& r = *d.r3d;
    while (total(r) + need > kShadowBudget) {
        size_t victim = r.shadows.size();
        for (size_t k = 0; k < r.shadows.size(); ++k)
            if (r.shadows[k]->last_use != r.serial &&
                (victim == r.shadows.size() || r.shadows[k]->last_use < r.shadows[victim]->last_use))
                victim = k;
        if (victim == r.shadows.size()) return true; // everything in use: exceed the budget
        if (!resolve(d, *r.shadows[victim])) return false;
        forget(d, victim);
    }
    return true;
}

Shadow* create(Device& d, const P::Mem& src, uint64_t bytes) {
    Render& r = *d.r3d;
    if (!make_room(d, bytes)) return nullptr;
    auto* s = gpu::make<Shadow>();
    if (!s) return nullptr;
    s->src = src;
    s->mem = lmem_alloc(d, bytes, kPage, false);
    if (!s->mem || !ggtt_map(d, s->mem) || !r.shadows.push(s)) {
        if (s->mem) lmem_free(d, s->mem);
        gpu::destroy(s);
        return nullptr;
    }
    return s;
}

Shadow* find(Device& d, uint64_t vram, bool depth) {
    for (Shadow* s : d.r3d->shadows)
        if (s->src.vram == vram && s->depth_buffer == depth) return s;
    return nullptr;
}

void drop(Device& d, Shadow* s) {
    Render& r = *d.r3d;
    for (size_t k = 0; k < r.shadows.size(); ++k)
        if (r.shadows[k] == s) return forget(d, k);
}

// Writes the depth shadows overlapping m back into linear memory.
bool resolve_range(Device& d, const P::Mem& m) {
    for (Shadow* s : d.r3d->shadows)
        if (s->depth_buffer && !s->src_valid && overlaps(s->src, m) && !resolve(d, *s)) return false;
    return true;
}

bool needs_shadow(const P::Texture& t) {
    return t.levels > 1 || layer_count(t) > 1 || t.target == abi::PipeTexTarget::k3D ||
           t.target == abi::PipeTexTarget::kCube || t.target == abi::PipeTexTarget::kCubeArray ||
           t.target == abi::PipeTexTarget::k2DArray;
}

// PipeTexture swizzle selector -> RENDER_SURFACE_STATE shader channel select (SCS_ZERO 0, ONE 1, RED 4 ..)
uint8_t scs(uint8_t sel) { return sel < 4 ? static_cast<uint8_t>(4 + sel) : sel == abi::kPipeSwz0 ? 0 : 1; }

} // namespace

bool depth_supported(Device& d, const P::Surface& zs) {
    DepthFmt f;
    return d.r3d && depth_fmt(zs.fmt, f) && zs.pitch && zs.width && zs.height && zs.width <= 16384 &&
           zs.height <= 16384;
}

bool tex_supported(Device&, const P::Texture& t) {
    if (fmt_tex(t.fmt) == kNoSurfaceFormat || !t.width || !t.height || t.width > 16384 || t.height > 16384) return false;
    if (t.target == abi::PipeTexTarget::k1DArray) return false;
    if (t.target == abi::PipeTexTarget::k1D && t.levels > 1) return false;
    if ((t.target == abi::PipeTexTarget::kCube || t.target == abi::PipeTexTarget::kCubeArray) && t.depth % 6) return false;
    return t.levels <= 15;
}

bool depth_target(Device& d, const P::Surface& zs, bool write, HwSurf& out) {
    Render& r = *d.r3d;
    DepthFmt f;
    if (!depth_fmt(zs.fmt, f)) return false;
    Shadow* s = find(d, zs.mem.vram, true);
    if (s && (s->fmt != zs.fmt || s->width != zs.width || s->height != zs.height || s->src_pitch != zs.pitch)) {
        if (!resolve(d, *s)) return false;
        drop(d, s);
        s = nullptr;
    }
    if (!s) {
        // Y tiles are 128 bytes x 32 rows (isl_tiled_memcpy.c); the pitch is a multiple of 128
        const uint32_t pitch = align(zs.width * f.bytes, 128), rows = align(zs.height, 32);
        s = create(d, zs.mem, uint64_t{pitch} * rows);
        if (!s) return false;
        s->fmt = zs.fmt, s->width = zs.width, s->height = zs.height, s->src_pitch = zs.pitch;
        s->pitch = pitch, s->depth_buffer = true;
    }
    s->last_use = r.serial;
    if (!s->shadow_valid && !upload_depth(d, *s)) return false;
    if (write) s->src_valid = false;
    out = HwSurf{};
    out.addr = s->mem.gtt, out.format = f.hw, out.width = zs.width, out.height = zs.height;
    out.pitch = s->pitch, out.tiled_y = true;
    return true;
}

bool depth_clear(Device& d, const P::Surface& zs, const P::Rect& r, bool depth, float z, uint8_t smask, uint8_t sval) {
    DepthFmt f;
    if (!depth_fmt(zs.fmt, f)) return false;
    const float zc = z < 0.0f ? 0.0f : z > 1.0f ? 1.0f : z;
    if (!before_gpu_write(d, zs.mem)) return false;
    if (zs.fmt == P::PipeFmt::kZ24UnormS8Uint && smask && smask != 0xff) {
        // partial stencil write masks need bit masking: CPU, the depth bits still use the GPU below
        if (!gpu_idle(d)) return false;
        volatile uint8_t* p = cpu_ptr(d, d.scanout.lmem + zs.mem.vram);
        for (uint32_t y = r.y; y < r.y + r.h; ++y)
            for (uint32_t x = r.x; x < r.x + r.w; ++x) {
                volatile uint8_t& b = p[uint64_t{y} * zs.pitch + 4 * x + 3];
                b = static_cast<uint8_t>((b & ~smask) | (sval & smask));
            }
        smask = 0;
    }
    uint32_t c[4] = {};
    uint8_t mask = 0;
    if (zs.fmt == P::PipeFmt::kZ16Unorm) {
        c[0] = gpu::sw::unorm(zc, 65535), mask = depth ? 1 : 0;
    } else if (zs.fmt == P::PipeFmt::kZ32Float) {
        __builtin_memcpy(&c[0], &zc, 4), mask = depth ? 1 : 0;
    } else {
        const uint32_t v = gpu::sw::unorm24(zc);
        c[0] = v & 0xff, c[1] = v >> 8 & 0xff, c[2] = v >> 16 & 0xff, c[3] = sval;
        mask = static_cast<uint8_t>((depth ? 0x7 : 0) | (smask ? 0x8 : 0));
    }
    if (mask) {
        HwSurf dst;
        dst.addr = pool_va(d, zs.mem.vram), dst.format = f.uint_fmt, dst.integer = true;
        dst.width = zs.width, dst.height = zs.height, dst.pitch = zs.pitch;
        if (!rect_clear_color(d, dst, r, c, mask)) return false;
    }
    shadows_gpu_wrote(d, zs.mem);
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
    const uint32_t top = t.max_level < t.levels - 1 ? t.max_level : t.levels - 1;
    out.min_lod = t.base_level < t.levels ? t.base_level : t.levels - 1;
    out.levels = top >= out.min_lod ? top - out.min_lod + 1 : 1;
    switch (t.target) {
    case abi::PipeTexTarget::k1D: out.type = kSurftype1D; break;
    case abi::PipeTexTarget::k3D: out.type = kSurftype3D; break;
    case abi::PipeTexTarget::kCube:
    case abi::PipeTexTarget::kCubeArray: out.type = kSurftypeCube; break;
    default: out.type = kSurftype2D; break;
    }
    out.depth = t.target == abi::PipeTexTarget::k3D ? t.depth : layer_count(t);
    if (!before_gpu_read(d, t.mem)) return false;
    if (!needs_shadow(t)) {
        out.addr = pool_va(d, t.mem.vram);
        out.pitch = (t.width + (fi.compressed ? 3 : 0)) / (fi.compressed ? 4 : 1) * fi.bytes;
        out.levels = 1, out.min_lod = 0;
        return true;
    }
    Shadow* s = find(d, t.mem.vram, false);
    if (s && (s->fmt != t.fmt || s->width != t.width || s->height != t.height || s->depth != t.depth ||
              s->levels != t.levels || s->target != static_cast<uint32_t>(t.target) || s->serial != t.serial)) {
        drop(d, s);
        s = nullptr;
    }
    const Layout y = layout(t);
    if (!s) {
        s = create(d, t.mem, y.bytes);
        if (!s) return false;
        s->fmt = t.fmt, s->width = t.width, s->height = t.height, s->depth = t.depth, s->levels = t.levels;
        s->target = static_cast<uint32_t>(t.target), s->serial = t.serial, s->pitch = y.pitch;
    }
    s->last_use = r.serial;
    if (!s->shadow_valid && !upload_tex(d, *s, t)) return false;
    out.addr = s->mem.gtt, out.pitch = y.pitch, out.qpitch = y.qpitch_px / y.bw;
    return true;
}

void shadows_gpu_wrote(Device& d, const P::Mem& m) {
    for (Shadow* s : d.r3d->shadows)
        if (overlaps(s->src, m)) s->shadow_valid = false;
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
        if (s->depth_buffer && !s->src_valid) ok &= resolve(d, *s);
        s->shadow_valid = false;
    }
    return ok;
}

} // namespace fb::xe
