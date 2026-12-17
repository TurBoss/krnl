// Intel Gen6 to Gen7.5 X tiles: layout of colour buffers for the screen and their linear rows for the CPU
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
    d.wr(lo, at | reg::kFenceValid);
    (void)d.rd(lo);
}

uint32_t arbiter_bit(const Device& d) { return 1u << (d.snb() ? 4 : 5); }

// With two memory channels address bits may be swizzled, by the GPU, its arbiter and the display alike or not at all.
bool swizzle_agrees(const Device& d) {
    const bool gpu = d.rd(reg::kTileCtl) & reg::kTileSwizzle, arbiter = d.rd(reg::kArbMode) & arbiter_bit(d);
    const bool display = d.rd(reg::kArbCtl) & reg::kArbCtlSwizzle;
    if (gpu == arbiter && gpu == display) return true;
    d.log("tiling: no X tiles, swizzling differs: GPU ", gpu, " display ", display);
    return false;
}

bool color_layout_hook(FbDev* self, ColorSurf& s) {
    constexpr uint32_t kShown = abi::kTexUseTarget | abi::kTexUseScanout, kMaxStride = 32768, kMaxStrideSnb = 4096 * 4;
    const Device& d = dev(self);
    const uint32_t dim = hw_caps(d).max_dim;
    if ((s.use & kShown) != kShown || !s.width || !s.height || s.width > dim || s.height > dim) return false;
    if (s.fmt != gpu::pipe::PipeFmt::kB8G8R8A8Unorm && s.fmt != gpu::pipe::PipeFmt::kB8G8R8A8Srgb) return false; // the plane's
    const uint32_t pitch = (s.width * 4 + kTileX - 1) & ~(kTileX - 1);
    if (pitch > (d.snb() ? kMaxStrideSnb : kMaxStride)) return false;
    s.tiling = kTilesX, s.pitch = pitch, s.align = kPage, s.shows = true;
    s.bytes = uint64_t{pitch} * ((s.height + kTileXRows - 1) & ~(kTileXRows - 1));
    return true;
}

// What the CPU reads is copied to cached memory, and back when it wrote there. Pixels it only writes combine in the aperture.
bool color_cpu_begin_hook(FbDev* self, const ColorSurf& s, const gpu::pipe::Rect& r, bool keep, CpuRows& out) {
    Device& d = dev(self);
    if (s.tiling != kTilesX || s.vram_off > d.vram_bytes || s.bytes > d.vram_bytes - s.vram_off) return false;
    if (r.x > s.width || r.w > s.width - r.x || r.y > s.height || r.h > s.height - r.y) return false;
    d.copied_rows = keep;
    if (keep) return tiles_read(d, s, r, out);
    if (!gpu_idle(d) || !fence_take(d, s.vram_off, s.bytes, s.pitch)) return false;
    const uint64_t at = s.vram_off + uint64_t{r.y} * s.pitch + uint64_t{r.x} * gpu::pipe::fmt_info(s.fmt).bytes;
    out = {const_cast<uint8_t*>(d.aperture) + at, s.pitch};
    return true;
}

void color_cpu_end_hook(FbDev* self, const ColorSurf& s, const gpu::pipe::Rect& r, bool written) {
    Device& d = dev(self);
    wmb();
    if (written && d.copied_rows && !tiles_write(d, s, r)) d.log("blt: pixels of the CPU did not reach a tiled buffer");
}

void vram_free_hook(FbDev* self, uint64_t off, uint64_t bytes) {
    fences_drop(dev(self), off, bytes);
    if (dev(self).pipe_vram_free) dev(self).pipe_vram_free(self, off, bytes);
}

} // namespace

uint32_t fence_count(const Device& d) { return d.gen7() ? 32 : 16; }

// Store commands write tiles at plain addresses, so the GPU may not swizzle (i915_gem_init_swizzling() has the registers). No
// engine uses tiles yet. The display keeps its setting while a plane shows tiles of the firmware.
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
bool fence_take(Device& d, uint64_t off, uint64_t bytes, uint32_t pitch) {
    if (off % kPage || bytes % kPage || !bytes || !pitch || pitch % kTileX) return false;
    if (d.fences.empty() && !d.fences.resize(fence_count(d))) return false;
    uint32_t oldest = 0;
    ++d.fence_use;
    for (uint32_t i = 0; i < d.fences.size(); ++i) {
        Fence& f = d.fences[i];
        if (f.bytes == bytes && f.off == off && f.pitch == pitch) return f.last_use = d.fence_use, true;
        if (f.last_use < d.fences[oldest].last_use) oldest = i;
    }
    fences_drop(d, off, bytes);
    fence_write(d, oldest, d.fences[oldest] = {off, bytes, pitch, d.fence_use});
    return true;
}

void color_hooks(Device& d) {
    if (!d.r3d || !d.r3d->ok || !d.tiles_x || !swizzle_agrees(d)) return;
    d.tile_scanout = true;
    d.color_layout = color_layout_hook, d.color_show = color_show_hook, d.color_2d = color_2d_hook;
    d.color_cpu_begin = color_cpu_begin_hook, d.color_cpu_end = color_cpu_end_hook;
    d.pipe_vram_free = d.hw_vram_free, d.hw_vram_free = vram_free_hook;
}

} // namespace fb::gen6
