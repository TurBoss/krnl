// Vivante GC pipe hooks: memory, fences, render target layouts and clears through the resolve engine
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/vivante-gc/pipe.h"
#include "drivers/vivante-gc/tex.h"
#include "drivers/fb_drv.h"

namespace fb::viv {

namespace P = gpu::pipe;

Pipe g_pipe;

namespace {

constexpr uint64_t kIdleUs = 10000000u;

uint64_t align_up64(uint64_t v, uint64_t a) { return (v + a - 1) / a * a; }

// Index of the first BO at or above gpu
uint32_t sys_lower(uint32_t gpu) {
    uint32_t lo = 0, hi = static_cast<uint32_t>(g_pipe.sys.size());
    while (lo < hi) {
        const uint32_t mid = (lo + hi) / 2;
        if (g_pipe.sys[mid].bo.gpu < gpu) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

bool take(FbDev* self, uint64_t bytes, uint64_t& off, uint8_t*& cpu) {
    Device& d = *g_pipe.dev;
    if (!bytes || bytes > 0xffffffffu - kPage) return false;
    if (self->sys_limit && (bytes > self->sys_limit || self->sys_used > self->sys_limit - bytes)) return false;
    SysBo sb;
    if (!bo_alloc(d, static_cast<uint32_t>(bytes), sb.bo)) return false;
    if (sb.bo.gpu < g_pipe.va_base + g_pipe.display_bytes) return bo_free(d, sb.bo), false;
    gpu::Vec<SysBo>& v = g_pipe.sys;
    const uint32_t at = sys_lower(sb.bo.gpu);
    if (!v.push(sb)) return bo_free(d, sb.bo), false;
    for (uint32_t i = static_cast<uint32_t>(v.size()) - 1; i > at; --i) v[i] = v[i - 1];
    v[at] = sb;
    self->sys_used += sb.bo.bytes;
    off = sb.bo.gpu - g_pipe.va_base, cpu = sb.bo.cpu;
    return true;
}

void give(FbDev* self, uint64_t off) {
    gpu::Vec<SysBo>& v = g_pipe.sys;
    const uint32_t at = sys_lower(gpu_addr(off));
    if (at >= v.size() || v[at].bo.gpu != gpu_addr(off)) return;
    self->sys_used -= v[at].bo.bytes;
    bo_free(*g_pipe.dev, v[at].bo);
    for (uint32_t i = at; i + 1 < v.size(); ++i) v[i] = v[i + 1];
    v.pop();
}

uint8_t* sys_cpu(const FbDev*, uint64_t off, uint64_t bytes) { return cpu_of(off, bytes); }

void wait_idle_hook(FbDev*) { wait_idle(); }

bool pipe_write(FbDev*, uint64_t dst, const void* data, uint32_t bytes) {
    uint8_t* cpu = cpu_of(dst, bytes);
    if (!cpu || !ready(dst, bytes)) return false;
    __builtin_memcpy(cpu, data, bytes);
    return true;
}

bool pipe_copy(FbDev*, uint64_t dst, uint64_t src, uint64_t bytes) {
    uint8_t *to = cpu_of(dst, bytes), *from = cpu_of(src, bytes);
    if (!to || !from || !ready(dst, bytes) || !ready(src, bytes)) return false;
    __builtin_memmove(to, from, bytes);
    return true;
}

uint64_t fence(FbDev*) {
    Device& d = *g_pipe.dev;
    flush(d);
    return d.next_seq - 1;
}

bool fence_passed(FbDev*, uint64_t token) {
    Device& d = *g_pipe.dev;
    progress(d);
    return passed(d, token);
}

void hw_flush(FbDev*) { flush(*g_pipe.dev); }

bool work(FbDev*, uint32_t n, GpuWork& w) {
    if (n) return false;
    const Device& d = *g_pipe.dev;
    w.count = static_cast<uint32_t>(d.next_seq);
    w.last = static_cast<uint32_t>(d.next_seq - 1);
    w.next = static_cast<uint32_t>(d.done_seq + 1);
    w.done = static_cast<uint32_t>(d.done_seq);
    return true;
}

uint32_t unorm(float v, uint32_t max) {
    const double c = v < 0.0f ? 0.0 : v > 1.0f ? 1.0 : v;
    return static_cast<uint32_t>(c * max + 0.5);
}

// Colour of a clear in the target's format, replicated to 32 bits for 16-bit pixels
uint32_t pack_color(const Target& t, const float* c) {
    const float r = t.swap_rb ? c[2] : c[0], g = c[1], b = t.swap_rb ? c[0] : c[2], a = c[3];
    switch (t.pe_fmt) {
    case rs::kFmtA4r4g4b4: {
        const uint32_t v = unorm(a, 15) << 12 | unorm(r, 15) << 8 | unorm(g, 15) << 4 | unorm(b, 15);
        return v | v << 16;
    }
    case rs::kFmtA1r5g5b5: {
        const uint32_t v = unorm(a, 1) << 15 | unorm(r, 31) << 10 | unorm(g, 31) << 5 | unorm(b, 31);
        return v | v << 16;
    }
    case rs::kFmtR5g6b5: {
        const uint32_t v = unorm(r, 31) << 11 | unorm(g, 63) << 5 | unorm(b, 31);
        return v | v << 16;
    }
    default: return unorm(a, 255) << 24 | unorm(r, 255) << 16 | unorm(g, 255) << 8 | unorm(b, 255);
    }
}

// Byte lanes of the RS of a component mask (bit 0 red) on a 32-bit target: bit (address & 15)
uint32_t color_lanes(const Target& t, uint32_t mask) {
    if (mask == 0xf) return 0xffff;
    if (t.s.cpp != 4) return 0;
    const uint32_t r = t.swap_rb ? 0 : 2, b = t.swap_rb ? 2 : 0;
    const uint32_t px = (mask & 1u ? 1u << r : 0u) | (mask & 2u ? 2u : 0u) | (mask & 4u ? 1u << b : 0u) | (mask & 8u ? 8u : 0u);
    return px * 0x1111u;
}

// The RS fills windows of 16 x 4 multiples
bool rs_fills(const Target& t) { return t.s.padded_w % rs::kWidthAlign == 0 && t.s.padded_h % rs::kHeightAlign == 0; }

struct ClearJob {
    Target t;
    uint32_t value = 0, lanes = 0;
};

// The RS writes every pixel or the tile status takes the clear (all lanes)
bool clear_target(Device& d, const ClearJob& j) {
    TsMeta* m = ts_meta(j.t);
    if (j.t.ts && m && j.lanes == 0xffff) {
        Cmds* c = cmds(kRsWords);
        if (!c) return false;
        batch_uses(j.t.off, j.t.bytes);
        if (!rs_ts_clear(*c, d.id, j.t.ts, j.t.s.ts_size)) return false;
        m->dirty = 1, m->clear_lo = m->clear_hi = j.value;
        return true;
    }
    if (!ts_flush(j.t)) return false;
    Cmds* c = cmds(kRsWords);
    if (!c) return false;
    batch_uses(j.t.off, j.t.bytes);
    RsOp o;
    o.dst = rs_image(j.t);
    o.width = j.t.s.padded_w, o.height = j.t.s.padded_h;
    o.clear = true, o.fill = j.value | uint64_t{j.value} << 32, o.clear_bits = j.lanes;
    return rs_emit(*c, d.id, o);
}

bool clear(FbDev* self, P::State& st, const P::Clear& c) {
    Device& d = *g_pipe.dev;
    if (d.id.has(Feat::kBltEngine)) return pipe_decline(*self, "clears of BLT engine cores are not implemented");
    display_sync(self);
    const bool masks = !(c.mask & abi::kPipeClearNoMasks);
    auto by_draw = [&](const char* why, uint32_t v = FbDev::kPipeNoReasonVal) {
        return g_pipe.clear_quad ? g_pipe.clear_quad(self, st, c) : pipe_decline(*self, why, v);
    };
    ClearJob jobs[P::kMaxTargets + 1];
    uint32_t n = 0;
    auto whole = [&](const P::Surface& s) {
        return !st.scissor_en || (!st.scissor.x && !st.scissor.y && st.scissor.w >= s.width && st.scissor.h >= s.height);
    };
    if (st.views > 1) return pipe_decline(*self, "layered clear");
    for (uint32_t i = 0; (c.mask & abi::kPipeClearColor) && i < st.ncolor; ++i) {
        const P::Surface& s = st.color[i];
        const uint32_t cm = masks ? st.blend[i].color_mask & 0xfu : 0xfu;
        if (!s.valid() || !cm) continue;
        ClearJob& j = jobs[n];
        if (!target_of(s, false, j.t)) return pipe_decline(*self, "colour target not in the driver's layout");
        if (!whole(s)) return by_draw("scissored clear");
        if (!rs_fills(j.t)) return by_draw("clear of an image the RS cannot fill");
        j.value = pack_color(j.t, c.color), j.lanes = color_lanes(j.t, cm);
        if (!j.lanes) return by_draw("masked clear of a 16-bit target");
        ++n;
    }
    const P::Surface& z = st.zs;
    if ((c.mask & (abi::kPipeClearDepth | abi::kPipeClearStencil)) && z.valid()) {
        if (st.stencil.valid()) return pipe_decline(*self, "separate stencil target");
        ClearJob& j = jobs[n];
        if (!target_of(z, true, j.t)) return pipe_decline(*self, "depth target not in the driver's layout");
        const bool cd = (c.mask & abi::kPipeClearDepth) && (!masks || st.ds.depth_write);
        const uint32_t sm = (c.mask & abi::kPipeClearStencil) ? (masks ? st.ds.front.writemask : 0xffu) : 0u;
        if (j.t.d24) {
            if (sm && sm != 0xff) return by_draw("partial stencil write mask", sm);
            j.lanes = (cd ? 0xeeeeu : 0u) | (sm ? 0x1111u : 0u);
            j.value = unorm(c.depth, 0xffffff) << 8 | c.stencil;
        } else {
            const uint32_t v = unorm(c.depth, 0xffff);
            j.lanes = cd ? 0xffffu : 0u, j.value = v | v << 16;
        }
        if (j.lanes) {
            if (!whole(z)) return by_draw("scissored clear");
            if (!rs_fills(j.t)) return by_draw("clear of an image the RS cannot fill");
            ++n;
        }
    }
    for (uint32_t i = 0; i < n; ++i)
        if (!reachable(jobs[i].t.off, jobs[i].t.bytes)) return pipe_decline(*self, "display memory not mapped");
    for (uint32_t i = 0; i < n; ++i)
        if (!clear_target(d, jobs[i])) return false;
    return true;
}

// Resolves of a whole multisampled colour target into a single-sampled one of its format: an RS copy that averages
// the samples of each pixel, the window in source samples within both paddings (Mesa etnaviv_rs.c:836-864)
bool blit_region(FbDev* self, const P::Surface& dst, const P::Surface& src, const P::Blit& b) {
    Device& d = *g_pipe.dev;
    if (d.id.has(Feat::kBltEngine) || src.samples < 2 || dst.samples != 1 || b.mask != abi::kPipeBlitColor) return false;
    const int32_t w = static_cast<int32_t>(src.width), h = static_cast<int32_t>(src.height);
    if (src.fmt != dst.fmt || dst.width != src.width || dst.height != src.height || b.clip.x || b.clip.y ||
        b.clip.w < src.width || b.clip.h < src.height)
        return false;
    auto whole = [&](const int32_t* r) { return !r[0] && !r[1] && r[2] == w && r[3] == h; };
    if (!whole(b.src) || !whole(b.dst)) return false;
    display_sync(self);
    Target st, dt;
    if (!target_of(src, false, st) || !target_of(dst, false, dt) || st.samples != src.samples) return false;
    const uint32_t xs = ms_x(st.samples), ys = ms_y(st.samples);
    const uint32_t ww = align_up(src.width, rs::kWidthAlign) * xs;
    uint32_t wh = align_up(src.height, rs::kHeightAlign) * ys;
    const uint32_t pipe_h = align_up(wh, rs::kHeightAlign * ys * d.id.pixel_pipes);
    if (!d.id.has(Feat::kSingleBuffer) && pipe_h <= st.s.padded_h && pipe_h / ys <= dt.s.padded_h) wh = pipe_h;
    if (ww > st.s.padded_w || wh > st.s.padded_h || ww / xs > dt.s.padded_w || wh / ys > dt.s.padded_h) return false;
    if (!reachable(st.off, st.bytes) || !reachable(dt.off, dt.bytes)) return false;
    // The destination's tile status gets every pixel first: its cleared tiles would hide what the RS writes
    if (!ts_flush(dt)) return false;
    Cmds* c = cmds(kRsWords);
    if (!c) return false;
    batch_uses(st.off, st.bytes), batch_uses(dt.off, dt.bytes);
    RsOp o;
    o.src = rs_image(st), o.dst = rs_image(dt), o.src.fmt = o.dst.fmt = dt.pe_fmt;
    o.width = ww, o.height = wh, o.down_x = xs > 1, o.down_y = ys > 1;
    return rs_emit(*c, d.id, o);
}

uint64_t zs_size(FbDev*, abi::PipeFmt fmt, uint32_t width, uint32_t height, uint32_t) {
    Target t;
    const Device& d = *g_pipe.dev;
    return target_layout(d, fmt, target_tiling(d), width, height, true, t) ? t.bytes : 0;
}

uint64_t zs_align(FbDev*, abi::PipeFmt, uint32_t, uint32_t, uint32_t) { return kPage; }

// kZ24UnormS8Uint has depth in bits 0-23, the PE's D24S8 in bits 8-31 (Mesa: S8_UINT_Z24_UNORM)
uint32_t to_pe_zs(uint32_t v) { return v << 8 | v >> 24; }
uint32_t from_pe_zs(uint32_t v) { return v >> 8 | v << 24; }

// CPU access to rectangle (x, y, w, h) of a target as packed rows, after the GPU work on it
bool target_rows(const Target& t, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint8_t* rows, uint32_t pitch,
                 bool write) {
    if (!w || !h || x > t.s.width || w > t.s.width - x || y > t.s.height || h > t.s.height - y) return false;
    uint8_t* img = cpu_of(t.off, t.bytes);
    if (!img || !ts_flush(t) || !ready(t.off, t.bytes)) return false;
    if (!t.d24) return surf_copy(t.s, img, x, y, w, h, rows, pitch, write), true;
    auto convert = [&](bool to_pe) {
        for (uint32_t j = 0; j < h; ++j) {
            uint32_t* r = reinterpret_cast<uint32_t*>(rows + uint64_t{j} * pitch);
            for (uint32_t i = 0; i < w; ++i) r[i] = to_pe ? to_pe_zs(r[i]) : from_pe_zs(r[i]);
        }
    };
    if (write) convert(true);
    surf_copy(t.s, img, x, y, w, h, rows, pitch, write);
    convert(false);
    return true;
}

// Depth BOs (driver_zs) and colour BOs in the driver's layout bound as textures
bool tex_target(const P::Texture& tex, uint32_t level, uint32_t layer, Target& t) {
    if (level || layer || tex.samples != 1 || tex.stencil || (!tex.driver_zs && !tex.tiling)) return false;
    P::Surface s;
    s.mem = tex.mem, s.fmt = tex.fmt, s.width = tex.width, s.height = tex.height, s.tiling = tex.tiling;
    s.driver_zs = tex.driver_zs;
    return target_of(s, tex.driver_zs, t);
}

uint64_t tex_size(FbDev*, const P::Texture& tex) {
    TexLayout l;
    return tex_layout(g_pipe.dev->id, tex, l) ? l.size : 0;
}

uint64_t tex_align(FbDev*, const P::Texture&) { return kPage; }

// CPU access to a texture in the driver's layout, after the GPU work on it
bool layout_rows(const P::Texture& tex, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                 uint8_t* rows, bool write) {
    TexLayout l;
    if (!tex_layout(g_pipe.dev->id, tex, l) || l.samples > 1 || level >= l.levels || layer >= l.images(level) || !w || !h)
        return false;
    const Surf& s = l.lv[level];
    const uint32_t lw = l.fmt.block ? s.width * 4 : s.width, lh = l.fmt.block ? s.height * 4 : s.height;
    if (x > lw || w > lw - x || y > lh || h > lh - y || tex.mem.size < l.size) return false;
    uint8_t* img = cpu_of(tex.mem.vram, l.size);
    if (!img || !ready(tex.mem.vram, l.size)) return false;
    if (!l.fmt.d24) return tex_rows(l, img, level, layer, x, y, w, h, rows, write), true;
    // D24X8 through a copy, the caller's rows stay as they are
    gpu::Vec<uint32_t> tmp;
    if (!tmp.resize(uint64_t{w} * h)) return false;
    uint32_t* in = reinterpret_cast<uint32_t*>(rows);
    if (write)
        for (uint64_t i = 0; i < tmp.size(); ++i) tmp[i] = to_pe_zs(in[i]);
    tex_rows(l, img, level, layer, x, y, w, h, reinterpret_cast<uint8_t*>(tmp.data()), write);
    if (!write)
        for (uint64_t i = 0; i < tmp.size(); ++i) in[i] = from_pe_zs(tmp[i]);
    return true;
}

bool tex_write(FbDev*, const P::Texture& tex, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w,
               uint32_t h, const void* data) {
    if (tex.driver_layout)
        return layout_rows(tex, level, layer, x, y, w, h, static_cast<uint8_t*>(const_cast<void*>(data)), true);
    Target t;
    if (!tex_target(tex, level, layer, t)) return false;
    const uint32_t pitch = w * t.s.cpp;
    if (!t.d24) return target_rows(t, x, y, w, h, static_cast<uint8_t*>(const_cast<void*>(data)), pitch, true);
    // The conversion must not change the caller's rows
    gpu::Vec<uint8_t> tmp;
    if (!tmp.resize(uint64_t{pitch} * h)) return false;
    __builtin_memcpy(tmp.data(), data, tmp.size());
    return target_rows(t, x, y, w, h, tmp.data(), pitch, true);
}

bool tex_read(FbDev*, const P::Texture& tex, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w,
              uint32_t h, void* data) {
    if (tex.driver_layout) return layout_rows(tex, level, layer, x, y, w, h, static_cast<uint8_t*>(data), false);
    Target t;
    return tex_target(tex, level, layer, t) && target_rows(t, x, y, w, h, static_cast<uint8_t*>(data), w * t.s.cpp, false);
}

bool color_target(const ColorSurf& c, Target& t) {
    P::Surface s;
    s.mem = {c.vram_off, c.bytes}, s.fmt = c.fmt, s.width = c.width, s.height = c.height, s.pitch = c.pitch;
    s.tiling = c.tiling;
    return c.tiling && target_of(s, false, t);
}

// Colour BOs drawn to get the native layout; the display shows linear rows only
bool color_layout(FbDev*, ColorSurf& c) {
    const Device& d = *g_pipe.dev;
    Target t;
    if (!(c.use & abi::kTexUseTarget)) return false;
    if (!target_layout(d, c.fmt, target_tiling(d), c.width, c.height, false, t)) return false;
    c.tiling = kTilingTag | static_cast<uint32_t>(t.s.tiling), c.pitch = t.s.stride, c.align = kPage;
    c.bytes = t.bytes, c.shows = false;
    return true;
}

bool color_show(FbDev*, const ColorSurf&, bool) { return false; }

bool color_cpu_begin(FbDev*, const ColorSurf& c, const P::Rect& r, bool keep, CpuRows& out) {
    Target t;
    if (!color_target(c, t) || !r.w || !r.h || !g_pipe.view.resize(uint64_t{r.w} * r.h * t.s.cpp)) return false;
    const uint32_t pitch = r.w * t.s.cpp;
    if (keep ? !target_rows(t, r.x, r.y, r.w, r.h, g_pipe.view.data(), pitch, false) : !(ts_flush(t) && ready(t.off, t.bytes)))
        return false;
    out.at = g_pipe.view.data(), out.pitch = pitch;
    return true;
}

void color_cpu_end(FbDev*, const ColorSurf& c, const P::Rect& r, bool written) {
    Target t;
    if (written && color_target(c, t) && g_pipe.view.size() >= uint64_t{r.w} * r.h * t.s.cpp)
        target_rows(t, r.x, r.y, r.w, r.h, g_pipe.view.data(), r.w * t.s.cpp, true);
}

bool color_read(FbDev*, const ColorSurf& c, const P::Rect& r, uint8_t* out, uint32_t pitch) {
    Target t;
    return color_target(c, t) && target_rows(t, r.x, r.y, r.w, r.h, out, pitch, false);
}

// Whole-surface copies from a tiled BO and fills of one through the RS; the RS takes no other windows
bool color_2d(FbDev* self, const ColorOp& op) {
    Device& d = *g_pipe.dev;
    if (d.id.has(Feat::kBltEngine) || !op.dst) return false;
    display_sync(self);
    const ColorSurf& dc = *op.dst;
    Target dt;
    const bool dst_tiled = color_target(dc, dt);
    if (op.kind == ColorOpKind::kFill) {
        if (!dst_tiled || op.x || op.y || op.w != dc.width || op.h != dc.height || !reachable(dt.off, dt.bytes)) return false;
        ClearJob j;
        j.t = dt, j.lanes = 0xffff;
        j.value = dt.s.cpp == 2 ? (op.pixel & 0xffffu) | op.pixel << 16 : op.pixel;
        return clear_target(d, j);
    }
    if (op.kind != ColorOpKind::kCopy || !op.src) return false;
    Target st;
    if (!color_target(*op.src, st) || op.x || op.y || op.sx || op.sy || op.bytes != st.s.cpp) return false;
    if (op.w % rs::kWidthAlign || op.h % rs::kHeightAlign || op.w > st.s.width || op.h > st.s.height) return false;
    RsImage dst;
    uint64_t dst_off = dc.vram_off, dst_bytes = dc.bytes;
    if (dst_tiled) {
        if (dt.s.tiling != st.s.tiling || dt.s.cpp != st.s.cpp || op.w > dt.s.width || op.h > dt.s.height) return false;
        if (!ts_flush(dt)) return false;
        dst = rs_image(dt), dst_bytes = dt.bytes;
    } else {
        if (dc.tiling || dc.pitch % 16 || dc.vram_off % 64 || op.w > dc.width || op.h > dc.height) return false;
        dst_bytes = uint64_t{dc.pitch} * op.h;
        dst = {gpu_addr(dst_off), 0, Tiling::kLinear, dc.pitch, rs_raw_format(st.s.cpp)};
    }
    // A split source fills both halves of the window only at the heights of the surface
    if (multi(st.s.tiling) && op.h != st.s.padded_h) return false;
    if (!reachable(st.off, st.bytes) || !reachable(dst_off, dst_bytes)) return false;
    const TsMeta* m = ts_meta(st);
    Cmds* c = cmds(kRsWords);
    if (!m || !c) return false;
    batch_uses(st.off, st.bytes), batch_uses(dst_off, dst_bytes);
    RsTs ts{st.ts, st.gpu, m->clear_lo | uint64_t{m->clear_hi} << 32};
    RsOp o;
    o.src = rs_image(st), o.dst = dst, o.width = op.w, o.height = op.h;
    o.ts = st.ts && m->dirty ? &ts : nullptr;
    return rs_emit(*c, d.id, o);
}

} // namespace

Tiling target_tiling(const Device& d) { return target_tiling(d.id); }

bool color_format(abi::PipeFmt f, uint32_t& pe, uint32_t& cpp, bool& swap_rb) {
    using F = abi::PipeFmt;
    swap_rb = false, cpp = 4;
    switch (f) {
    case F::kB8G8R8A8Unorm: pe = rs::kFmtA8r8g8b8; return true;
    case F::kR8G8B8A8Unorm: pe = rs::kFmtA8r8g8b8, swap_rb = true; return true;
    case F::kB5G6R5Unorm: pe = rs::kFmtR5g6b5, cpp = 2; return true;
    case F::kB4G4R4A4Unorm: pe = rs::kFmtA4r4g4b4, cpp = 2; return true;
    case F::kB5G5R5A1Unorm: pe = rs::kFmtA1r5g5b5, cpp = 2; return true;
    default: return false;
    }
}

bool target_layout(const Device& d, abi::PipeFmt fmt, Tiling tiling, uint32_t w, uint32_t h, bool depth, Target& t) {
    t = Target{};
    uint32_t cpp = 4;
    if (depth) {
        if (fmt != abi::PipeFmt::kZ16Unorm && fmt != abi::PipeFmt::kZ24UnormS8Uint) return false;
        t.d24 = fmt == abi::PipeFmt::kZ24UnormS8Uint, cpp = t.d24 ? 4 : 2;
    } else if (!color_format(fmt, t.pe_fmt, cpp, t.swap_rb)) {
        return false;
    }
    const uint32_t max = d.id.has(Feat::kRenderTarget8k) ? 8192 : 2048;
    if (w > max || h > max || !surf_init(t.s, tiling, cpp, w, h, d.id.pixel_pipes, true)) return false;
    t.fmt = fmt, t.depth = depth;
    uint64_t at = align_up64(t.s.size, kPage);
    // Tile status where the RS can clear it (the BLT engine of HALTI5 cores is not implemented)
    if (d.id.has(Feat::kFastClear) && !d.id.has(Feat::kBltEngine)) {
        t.s.ts_size = ts_bytes(t.s.size, d.id.ts_bits_per_tile(), multi(tiling) ? d.id.pixel_pipes : 1);
        t.ts_rel = at, at += align_up64(t.s.ts_size, kPage);
    }
    t.meta_rel = at;
    t.bytes = align_up64(at + sizeof(TsMeta), kPage);
    return true;
}

bool target_place(Target& t, uint64_t off, uint64_t size) {
    if (size < t.bytes || off % 64 || !reachable(off, t.bytes) || !cpu_of(off, t.bytes)) return false;
    t.off = off, t.gpu = gpu_addr(off), t.gpu1 = multi(t.s.tiling) ? t.gpu + static_cast<uint32_t>(t.s.pipe_off) : t.gpu;
    t.ts = t.s.ts_size ? gpu_addr(off + t.ts_rel) : 0;
    return true;
}

// An image of a level of a texture in the driver's layout: tiled or supertiled, no tile status; where the PE writes
// the split layout, draws go to a split copy (draw.cc)
bool level_target(const Device& d, const P::Surface& s, bool depth, Target& t) {
    if (s.layers != 1) return false;
    P::Texture tex;
    tex.fmt = s.fmt, tex.target = s.target, tex.width = s.tex_width, tex.height = s.tex_height, tex.depth = s.depth;
    tex.levels = s.levels, tex.samples = s.samples, tex.use = s.use, tex.driver_layout = true;
    TexLayout l;
    if (!tex_layout(d.id, tex, l) || l.fmt.block || s.level >= l.levels || s.layer >= l.images(s.level) || s.mem.size < l.size)
        return false;
    t = Target{};
    uint32_t cpp = 4;
    if (depth) {
        if (s.fmt != abi::PipeFmt::kZ16Unorm && s.fmt != abi::PipeFmt::kZ24UnormS8Uint) return false;
        t.d24 = s.fmt == abi::PipeFmt::kZ24UnormS8Uint, cpp = t.d24 ? 4 : 2;
    } else if (!color_format(s.fmt, t.pe_fmt, cpp, t.swap_rb)) {
        return false;
    }
    const uint32_t max = d.id.has(Feat::kRenderTarget8k) ? 8192 : 2048;
    t.s = l.lv[s.level], t.fmt = s.fmt, t.depth = depth, t.meta = false, t.samples = l.samples;
    if (t.s.cpp != cpp || t.s.width > max || t.s.height > max) return false;
    const uint64_t off = s.mem.vram + l.off[s.level] + t.s.size * s.layer;
    if (off % 64 || !reachable(off, t.s.size) || !cpu_of(off, t.s.size)) return false;
    t.off = off, t.bytes = t.s.size, t.gpu = gpu_addr(off);
    t.gpu1 = multi(t.s.tiling) ? t.gpu + static_cast<uint32_t>(t.s.pipe_off) : t.gpu;
    return true;
}

bool target_of(const P::Surface& s, bool depth, Target& t) {
    const Device& d = *g_pipe.dev;
    if (s.tex_width) return level_target(d, s, depth, t);
    if (depth ? !s.driver_zs : (s.tiling & ~0xffu) != kTilingTag) return false;
    if (s.samples != 1 || s.level || s.layer) return false;
    const uint32_t w = s.tex_width ? s.tex_width : s.width, h = s.tex_height ? s.tex_height : s.height;
    const Tiling tiling = depth ? target_tiling(d) : static_cast<Tiling>(s.tiling & 0xffu);
    if (!target_layout(d, s.fmt, tiling, w, h, depth, t) || (!depth && s.pitch && s.pitch != t.s.stride)) return false;
    return target_place(t, s.mem.vram, s.mem.size);
}

TsMeta* ts_meta(const Target& t) {
    return t.meta ? reinterpret_cast<TsMeta*>(cpu_of(t.off + t.meta_rel, sizeof(TsMeta))) : nullptr;
}

RsImage rs_image(const Target& t) { return {t.gpu, t.gpu1, t.s.tiling, t.s.stride, rs_raw_format(t.s.cpp)}; }

bool ts_flush(const Target& t) {
    if (!t.ts) return true;
    TsMeta* m = ts_meta(t);
    if (!m) return false;
    if (!m->dirty) return true;
    Device& d = *g_pipe.dev;
    Cmds* c = cmds(kRsWords);
    if (!c) return false;
    batch_uses(t.off, t.bytes);
    RsTs ts{t.ts, t.gpu, m->clear_lo | uint64_t{m->clear_hi} << 32};
    RsOp o;
    o.src = o.dst = rs_image(t);
    o.width = t.s.padded_w, o.height = t.s.padded_h, o.ts = &ts;
    if (!rs_emit(*c, d.id, o)) return false;
    m->dirty = 0;
    return true;
}

bool rs_copy(const Target& src, const Target& dst, uint32_t w, uint32_t h) {
    Device& d = *g_pipe.dev;
    Cmds* c = cmds(kRsWords);
    if (!c) return false;
    batch_uses(src.off, src.bytes), batch_uses(dst.off, dst.bytes);
    const TsMeta* m = src.ts ? ts_meta(src) : nullptr;
    if (src.ts && !m) return false;
    RsTs ts{src.ts, src.gpu, m ? m->clear_lo | uint64_t{m->clear_hi} << 32 : 0};
    RsOp o;
    o.src = rs_image(src), o.dst = rs_image(dst), o.width = w, o.height = h;
    o.ts = m && m->dirty ? &ts : nullptr;
    return rs_emit(*c, d.id, o);
}

// The smallest idle scratch BO that holds t; else idle ones go and a new one comes
bool scratch_place(Target& t) {
    Device& d = *g_pipe.dev;
    gpu::Vec<uint32_t>& v = g_pipe.scratch;
    progress(d);
    auto idle = [&](uint32_t gpu) {
        const SysBo* b = sys_find(gpu, 1);
        return b && !b->in_batch && (!b->seq || passed(d, b->seq)) ? b : nullptr;
    };
    uint32_t best = ~0u;
    uint64_t best_bytes = 0;
    for (uint32_t i = 0; i < v.size(); ++i)
        if (const SysBo* b = idle(v[i]); b && b->bo.bytes >= t.bytes && (best == ~0u || b->bo.bytes < best_bytes))
            best = i, best_bytes = b->bo.bytes;
    uint64_t off = 0;
    if (best != ~0u) {
        off = v[best] - g_pipe.va_base;
    } else {
        for (uint32_t i = 0; i < v.size();)
            if (idle(v[i])) give(g_pipe.fb, v[i] - g_pipe.va_base), v[i] = v[v.size() - 1], v.pop();
            else ++i;
        uint8_t* cpu = nullptr;
        if (!take(g_pipe.fb, align_up64(t.bytes, kPage), off, cpu)) return false;
        if (!v.push(gpu_addr(off))) return give(g_pipe.fb, off), false;
    }
    t.off = off, t.gpu = gpu_addr(off), t.gpu1 = multi(t.s.tiling) ? t.gpu + static_cast<uint32_t>(t.s.pipe_off) : t.gpu;
    batch_uses(off, t.bytes);
    return true;
}

SysBo* sys_find(uint32_t gpu, uint64_t bytes) {
    const uint32_t at = sys_lower(gpu + 1);
    if (!at) return nullptr;
    SysBo& b = g_pipe.sys[at - 1];
    return gpu - b.bo.gpu < b.bo.bytes && bytes <= b.bo.bytes - (gpu - b.bo.gpu) ? &b : nullptr;
}

uint8_t* cpu_of(uint64_t off, uint64_t bytes) {
    const FbDev* fb = g_pipe.fb;
    if (off + bytes <= fb->vram_bytes) return reinterpret_cast<uint8_t*>(const_cast<uint32_t*>(fb->pixels)) + off;
    if (off < g_pipe.display_bytes || off > 0xffffffffu) return nullptr;
    SysBo* b = sys_find(gpu_addr(off), bytes);
    return b ? b->bo.cpu + (gpu_addr(off) - b->bo.gpu) : nullptr;
}

bool reachable(uint64_t off, uint64_t bytes) { return !bytes || off >= g_pipe.display_bytes || g_pipe.display_bus; }

Cmds* cmds(uint32_t words) {
    Device& d = *g_pipe.dev;
    Cmds* c = batch_cmds(d, g_pipe.batch);
    if (c && c->room() < words) {
        if (!flush(d)) return nullptr;
        c = batch_cmds(d, g_pipe.batch);
    }
    return c && c->room() >= words ? c : nullptr;
}

void batch_uses(uint64_t off, uint64_t bytes) {
    SysBo* b = bytes && off >= g_pipe.display_bytes ? sys_find(gpu_addr(off), 1) : nullptr;
    if (!b || b->in_batch) return;
    if (g_pipe.batch_bos.push(b->bo.gpu)) b->in_batch = true;
}

bool flush(Device& d) {
    if (!g_pipe.batch.open()) return true;
    const uint64_t seq = batch_flush(d, g_pipe.batch);
    for (uint32_t gpu : g_pipe.batch_bos)
        if (SysBo* b = sys_find(gpu, 1)) b->in_batch = false, b->seq = seq ? seq : b->seq;
    g_pipe.batch_bos.clear();
    return seq != 0;
}

void wait_idle() {
    Device& d = *g_pipe.dev;
    flush(d);
    if (!wait(d, d.next_seq - 1, kIdleUs) && !d.lost) recover(d, "idle wait");
}

// Display memory has no use tracking: all work finishes
bool ready(uint64_t off, uint64_t bytes) {
    Device& d = *g_pipe.dev;
    SysBo* b = off >= g_pipe.display_bytes ? sys_find(gpu_addr(off), bytes) : nullptr;
    if (!b) return wait_idle(), !d.lost;
    if (b->in_batch && !flush(d)) return false;
    return !b->seq || wait(d, b->seq, kIdleUs);
}

void display_sync(FbDev* self) {
    Device& d = *g_pipe.dev;
    const uint64_t bus = self->vram_bus;
    if (bus == g_pipe.display_bus || !g_pipe.display_bytes) return;
    wait_idle();
    if (g_pipe.display_bus) unmap_at(d, g_pipe.va_base, g_pipe.display_bytes);
    g_pipe.display_bus = 0;
    const uint64_t pages = g_pipe.display_bytes / kPage;
    gpu::Vec<uint64_t> bus_pages;
    if (!bus || bus % kPage || bus + g_pipe.display_bytes > page_limit(d) || !bus_pages.resize(pages)) return;
    for (uint64_t i = 0; i < pages; ++i) bus_pages[i] = bus + i * kPage;
    if (map_at(d, g_pipe.va_base, bus_pages.data(), static_cast<uint32_t>(pages))) g_pipe.display_bus = bus;
}

bool attach_pipe(FbDev& fb, Device& d) {
    g_pipe.dev = &d, g_pipe.fb = &fb, d.fbdev = &fb;
    // Display memory at the lowest free GPU address, sys BOs above it: their offsets follow vram_bytes
    g_pipe.display_bytes = align_up64(fb.vram_bytes, kPage);
    const uint64_t span = g_pipe.display_bytes ? g_pipe.display_bytes : kPage;
    const uint64_t at = d.va.alloc(span, kPage);
    if (!at || at + span > 0xffffffffu) return false;
    d.va.reserve_below(at + span);
    g_pipe.va_base = static_cast<uint32_t>(at);
    uint64_t total = 0, largest = 0;
    uint32_t spans = 0;
    d.va.free_stats(total, largest, spans);
    fb.sys_reach = total, fb.sys_max_addr = page_limit(d);
    fb.hw_sys_take = take, fb.hw_sys_give = give, fb.hw_sys_cpu = sys_cpu;
    fb.hw_fence = fence, fb.hw_fence_passed = fence_passed;
    fb.hw_wait_idle = wait_idle_hook, fb.hw_flush = hw_flush, fb.hw_work = work;
    fb.pipe_write = pipe_write, fb.pipe_copy = pipe_copy;
    fb.pipe_clear = clear, fb.pipe_blit_region = blit_region;
    fb.pipe_zs_size = zs_size, fb.pipe_zs_align = zs_align;
    fb.pipe_tex_size = tex_size, fb.pipe_tex_align = tex_align;
    fb.pipe_tex_write = tex_write, fb.pipe_tex_read = tex_read;
    fb.color_layout = color_layout, fb.color_show = color_show, fb.color_cpu_begin = color_cpu_begin;
    fb.color_cpu_end = color_cpu_end, fb.color_read = color_read, fb.color_2d = color_2d;
    fb.tile_scanout = true;
    display_sync(&fb);
    return true;
}

} // namespace fb::viv
