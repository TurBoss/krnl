// Intel Gen6 to Gen7.5 colour buffers: X tiles for the screen, Y tiles for others, and their linear rows for the CPU
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/intel-common/render.h"
#include "regs.h"

namespace fb::gen6 {

namespace {

// i965_write_fence_reg() of i915: off while its halves change
void fence_write(const Device& d, uint32_t i, const Fence& f) {
    const uint32_t lo = reg::kFenceLo + i * 8, at = d.pool + static_cast<uint32_t>(f.off);
    wmb();
    d.wr(lo, 0);
    (void)d.rd(lo);
    if (!f.bytes) return;
    d.wr(reg::kFenceHi + i * 8, (at + static_cast<uint32_t>(f.bytes) - kPage) | (f.pitch / 128 - 1));
    d.wr(lo, at | (f.tiling == kTilesY ? reg::kFenceTileY : 0u) | reg::kFenceValid);
    (void)d.rd(lo);
}

uint32_t align(uint32_t v, uint32_t a) { return (v + a - 1) / a * a; }

uint32_t arbiter_bit(const Device& d) { return 1u << (d.snb() ? 4 : 5); }

// With two memory channels address bits may be swizzled, by the GPU, its arbiter and the display alike or not at all.
bool swizzle_agrees(const Device& d) {
    const bool gpu = d.rd(reg::kTileCtl) & reg::kTileSwizzle, arbiter = d.rd(reg::kArbMode) & arbiter_bit(d);
    const bool display = d.rd(reg::kArbCtl) & reg::kArbCtlSwizzle;
    if (gpu == arbiter && gpu == display) return true;
    d.log("tiling: no X tiles, swizzling differs: GPU ", gpu, " display ", display);
    return false;
}

namespace P = gpu::pipe;

// The display takes no Y tiles and the render engine is slower in X tiles: PRM volume 1 part 2, 4.5.4 and 4.5.5.
bool color_layout_hook(FbDev* self, ColorSurf& s) {
    constexpr uint32_t kMaxStride = 32768, kMaxStrideSnb = 4096 * 4;
    const Device& d = dev(self);
    const HwCaps& hw = hw_caps(d);
    const uint32_t bytes = P::fmt_info(s.fmt).bytes;
    if (!(s.use & abi::kTexUseTarget) || !s.width || !s.height || s.width > hw.max_dim || s.height > hw.max_dim || !fmt_render(s.fmt) ||
        !bytes || bytes & (bytes - 1) || bytes > hw.max_tiled_bytes)
        return false;
    const uint32_t stride = align(s.width * bytes, kTileX);
    s.shows = s.use & abi::kTexUseScanout && (s.fmt == P::PipeFmt::kB8G8R8A8Unorm || s.fmt == P::PipeFmt::kB8G8R8A8Srgb) &&
              stride <= (d.snb() ? kMaxStrideSnb : kMaxStride);
    s.tiling = s.shows ? kTilesX : kTilesY, s.align = kPage;
    s.pitch = s.shows ? stride : align(s.width * bytes, kTileY);
    s.bytes = uint64_t{s.pitch} * align(s.height, s.shows ? kTileXRows : kTileYRows);
    return s.pitch <= hw.max_pitch;
}

// What the CPU reads is copied to cached memory, and back when it wrote there. Pixels it only writes combine in the aperture.
bool color_cpu_begin_hook(FbDev* self, const ColorSurf& s, const P::Rect& r, bool keep, CpuRows& out) {
    Device& d = dev(self);
    if (!s.tiling || !pool_has(d, s.vram_off, s.bytes)) return false;
    if (r.x > s.width || r.w > s.width - r.x || r.y > s.height || r.h > s.height - r.y) return false;
    d.copied_rows = keep || s.vram_off >= d.vram_bytes;
    if (d.copied_rows) return keep ? tiles_read(d, s, r, out) : tiles_rows(d, s, r, out);
    if ((!gpu_idle(d) && !d.hw_lost) || !fence_take(d, s.vram_off, s.bytes, s.pitch, s.tiling)) return false;
    const uint64_t at = s.vram_off + uint64_t{r.y} * s.pitch + uint64_t{r.x} * P::fmt_info(s.fmt).bytes;
    out = {const_cast<uint8_t*>(d.aperture) + at, s.pitch};
    return true;
}

void color_cpu_end_hook(FbDev* self, const ColorSurf& s, const P::Rect& r, bool written) {
    Device& d = dev(self);
    wmb();
    if (written && d.copied_rows && !tiles_write(d, s, r)) d.log("tiling: pixels of the CPU did not reach a tiled buffer");
}

void vram_free_hook(FbDev* self, uint64_t off, uint64_t bytes) {
    fences_drop(dev(self), off, bytes);
    if (dev(self).pipe_vram_free) dev(self).pipe_vram_free(self, off, bytes);
}

} // namespace

uint32_t fence_count(const Device& d) { return d.gen7() ? 32 : 16; }

// Store commands write tiles at plain addresses, so the GPU may not swizzle (i915_gem_init_swizzling() has the registers).
// The display keeps its setting while a plane shows tiles of the firmware.
void swizzle_off(Device& d) {
    const uint32_t ctl = d.rd(reg::kTileCtl), mode = d.rd(reg::kArbMode), display = d.rd(reg::kArbCtl), planes = tiled_planes(d);
    const auto on = [&] { return d.rd(reg::kTileCtl) & reg::kTileSwizzle || d.rd(reg::kArbMode) & arbiter_bit(d); };
    if (planes) d.log("tiling: planes of the firmware still show tiles: ", planes);
    const bool gpu = on(), show = display & reg::kArbCtlSwizzle && !planes;
    if (show) d.wr(reg::kArbCtl, display & ~reg::kArbCtlSwizzle);
    if (gpu) d.wr(reg::kTileCtl, ctl & ~reg::kTileSwizzle), d.wr(reg::kArbMode, arbiter_bit(d) << 16); // masked
    if (!gpu && !show) return;
    d.log("tiling: swizzling off, control ", ctl, " -> ", d.rd(reg::kTileCtl));
    d.log("tiling: arbiter mode ", mode, " -> ", d.rd(reg::kArbMode));
    d.log("tiling: display arbiter ", display, " -> ", d.rd(reg::kArbCtl));
    if ((d.swizzled = on())) d.log("tiling: the GPU still swizzles, textures stay linear");
}

void fences_clear(Device& d) {
    d.fences.clear();
    for (uint32_t i = 0; i < fence_count(d); ++i) fence_write(d, i, {});
}

void fences_drop(Device& d, uint64_t off, uint64_t bytes) {
    for (uint32_t i = 0; i < d.fences.size(); ++i) {
        Fence& f = d.fences[i];
        if (f.bytes && f.off < off + bytes && off < f.off + f.bytes) fence_write(d, i, f = {});
    }
}

// Takes the register that was not used for the longest time when all are in use.
bool fence_take(Device& d, uint64_t off, uint64_t bytes, uint32_t pitch, uint32_t tiling) {
    if (off % kPage || bytes % kPage || !bytes || !pitch || pitch % (tiling == kTilesY ? kTileY : kTileX)) return false;
    if (d.fences.empty() && !d.fences.resize(fence_count(d))) return false;
    uint32_t oldest = 0;
    ++d.fence_use;
    for (uint32_t i = 0; i < d.fences.size(); ++i) {
        Fence& f = d.fences[i];
        if (f.bytes == bytes && f.off == off && f.pitch == pitch && f.tiling == tiling) return f.last_use = d.fence_use, true;
        if (f.last_use < d.fences[oldest].last_use) oldest = i;
    }
    fences_drop(d, off, bytes);
    fence_write(d, oldest, d.fences[oldest] = {off, bytes, pitch, tiling, d.fence_use});
    return true;
}

namespace {

P::Mem mem_of(const ColorSurf& s, uint32_t y, uint32_t rows) {
    return s.tiling ? P::Mem{s.vram_off, s.bytes} : P::Mem{s.vram_off + uint64_t{y} * s.pitch, uint64_t{rows} * s.pitch};
}

// Pixels as unsigned integers, whose size linear rows are aligned to (PRM volume 4 part 1, Surface Base Address)
bool raw_surf(const Device& d, const ColorSurf& s, uint32_t bytes, uint32_t w, uint32_t h, HwSurf& out) {
    out.addr = pool_gtt(d) + s.vram_off, out.pitch = s.pitch, out.width = w, out.height = h;
    out.format = fmt_uint_alias(bytes), out.integer = true, out.set_tiling(s.tiling);
    const uint32_t dim = hw_caps(d).max_dim;
    return w <= dim && h <= dim && s.pitch <= hw_caps(d).max_pitch && (s.tiling || !((s.vram_off | s.pitch) & (bytes - 1)));
}

HwSurf rows_surf(uint64_t gtt, uint32_t row, uint32_t bytes, uint32_t w, uint32_t h) {
    HwSurf s;
    s.addr = gtt, s.pitch = row, s.width = w, s.height = h, s.format = fmt_uint_alias(bytes), s.integer = true;
    return s;
}

} // namespace

bool tiles_draw(Device& d, const ColorSurf& s, const P::Rect& r, uint64_t gtt, uint32_t row, bool write) {
    const uint32_t bytes = P::fmt_info(s.fmt).bytes;
    CopyRect c;
    HwSurf tiles, rows = rows_surf(gtt, row, bytes, r.w, r.h);
    if (!raw_surf(d, s, bytes, s.width, s.height, tiles)) return false;
    c.w = r.w, c.h = r.h, c.dst = write ? tiles : rows, c.src = write ? rows : tiles;
    (write ? c.dx : c.sx) = r.x, (write ? c.dy : c.sy) = r.y;
    return rect_copies(d, &c, 1);
}

// The blitter of Sandy Bridge knows no Y tiles, that of Haswell waits for the render engine at every change of its tiling.
bool tiles_2d(Device& d, const ColorOp& op) {
    const ColorSurf& to = *op.dst;
    const P::Rect r{op.x, op.y, op.w, op.h};
    HwSurf dst, src;
    if (!raw_surf(d, to, op.bytes, to.width, to.height, dst) || !before_gpu_write(d, mem_of(to, op.y, op.h))) return false;
    if (op.kind == ColorOpKind::kFill) {
        const uint32_t c[4] = {op.bytes < 4 ? op.pixel & ((1u << op.bytes * 8) - 1) : op.pixel};
        if (op.bytes > 4 || !rect_clear_color(d, dst, r, c, 0xf)) return false;
    } else if (op.kind == ColorOpKind::kCopy) {
        const ColorSurf& from = *op.src;
        if (!raw_surf(d, from, op.bytes, from.width, from.height, src) || !before_gpu_read(d, mem_of(from, op.sy, op.h))) return false;
        CopyRect c[2];
        c[0].dst = dst, c[0].src = src, c[0].w = op.w, c[0].h = op.h;
        c[0].dx = op.x, c[0].dy = op.y, c[0].sx = op.sx, c[0].sy = op.sy;
        const auto apart = [](uint32_t a, uint32_t b, uint32_t n) { return a >= b + n || b >= a + n; };
        if (from.vram_off == to.vram_off && !apart(op.x, op.sx, op.w) && !apart(op.y, op.sy, op.h)) {
            const uint32_t row = align(op.w * op.bytes, 64);
            if (!staging(d, uint64_t{row} * op.h)) return false;
            c[1] = c[0], c[0].dst = c[1].src = rows_surf(d.r3d->staging.gtt, row, op.bytes, op.w, op.h);
            c[0].dx = c[0].dy = c[1].sx = c[1].sy = 0;
            if (!rect_copies(d, &c[0], 1) || !rect_copies(d, &c[1], 1)) return false;
        } else if (!rect_copies(d, c, 1)) {
            return false;
        }
    } else {
        return false;
    }
    shadows_gpu_wrote(d, mem_of(to, op.y, op.h));
    return true;
}

void color_hooks(Device& d) {
    if (!d.r3d || !d.r3d->ok || !d.tiles_x || !swizzle_agrees(d)) return;
    d.tile_scanout = true;
    d.color_layout = color_layout_hook, d.color_show = color_show_hook, d.color_2d = color_2d_hook;
    d.color_read = color_read_hook, d.color_cpu_begin = color_cpu_begin_hook, d.color_cpu_end = color_cpu_end_hook;
    d.pipe_vram_free = d.hw_vram_free, d.hw_vram_free = vram_free_hook;
}

} // namespace fb::gen6
