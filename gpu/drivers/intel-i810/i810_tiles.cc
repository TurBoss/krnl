// intel-i810: colour buffers in X tiles behind a fence: layout, 2D operations and CPU views through the aperture
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// The X driver tiles the back and the depth buffer of DRI with fences of a power of two of 512 KiB to 32 MiB, on a
// boundary of their size, at pitches of 512 bytes to 4 KiB (I810SetTiledMemory). A fence turns every access through
// the GTT into tiled addresses: the CPU in the aperture, the blitter and the 3D engine, which keeps the tile geometry
// out of the driver. The display reads the pages without it, so tiled buffers are never shown.

#include "drivers/intel-i810/i810_internal.h"

namespace fb::i810 {

uint32_t tile_pitch(uint32_t width, uint32_t cpp) {
    const uint32_t bytes = width * cpp;
    return bytes <= 512u ? 512u : pow2_ceil(bytes);
}

// The fence size: rows in whole tiles, at least 512 KiB
uint32_t tiled_bytes(uint32_t pitch, uint32_t height) {
    const uint64_t bytes = uint64_t{pitch} * align_to(height, kTileH);
    return bytes <= kFenceMin ? kFenceMin : bytes > kFenceMax ? 0u : pow2_ceil(static_cast<uint32_t>(bytes));
}

bool surface_fence(I810Dev* d, uint64_t off, uint32_t tiling, uint32_t pitch, uint32_t height, bool pin) {
    if (tiling != kTiling) return !tiling;
    const uint32_t bytes = tiled_bytes(pitch, height);
    return bytes && off + bytes <= d->aperture && fence_need(d, static_cast<uint32_t>(off), bytes, pitch, pin);
}

namespace {

bool tiled_ok(const ColorSurf& c) { return c.tiling == kTiling && c.pitch && tiled_bytes(c.pitch, c.height) == c.bytes; }

// The CPU waits for the work through the fence of the buffer
bool cpu_wait(I810Dev* d, const ColorSurf& c) {
    for (const Fence& f : d->fence)
        if (f.bytes && f.start == c.vram_off && f.used) {
            if (f.used > d->seq) emit_seq(d);
            return wait_seq(d, f.used);
        }
    return true;
}

// 565 targets the 3D engine draws to; their sizes stay within the drawing rectangle
bool color_layout(FbDev* self, ColorSurf& c) {
    const I810Dev* d = dev_of(self);
    if (c.fmt != PipeFmt::kB5G6R5Unorm || !c.width || !c.height || c.width > 2048u || c.height > 2048u) return false;
    c.tiling = kTiling, c.pitch = tile_pitch(c.width, 2), c.bytes = tiled_bytes(c.pitch, c.height), c.align = static_cast<uint32_t>(c.bytes);
    c.shows = false;
    return c.bytes && c.bytes <= d->aperture;
}

bool color_show(FbDev* self, const ColorSurf& c, bool vsync) {
    if (c.tiling || pipe::fmt_info(c.fmt).bytes != self->bpp / 8u || c.width != self->width || c.height < self->height || c.pitch != self->pitch ||
        c.vram_off > 0xffffffffu)
        return false;
    return hw_set_scanout(self, static_cast<uint32_t>(c.vram_off), vsync);
}

bool color_cpu_begin(FbDev* self, const ColorSurf& c, const pipe::Rect& r, bool, CpuRows& out) {
    I810Dev* d = dev_of(self);
    if (!tiled_ok(c) || !r.w || !r.h || (r.x + r.w) * 2u > c.pitch || r.y + r.h > c.height || self->hw_lost) return false;
    if (!surface_fence(d, c.vram_off, c.tiling, c.pitch, c.height, true) || !cpu_wait(d, c)) return false;
    out.at = const_cast<uint8_t*>(reinterpret_cast<volatile uint8_t*>(self->pixels)) + c.vram_off + uint64_t{r.y} * c.pitch + r.x * 2u;
    out.pitch = c.pitch;
    return true;
}

void color_cpu_end(FbDev* self, const ColorSurf& c, const pipe::Rect&, bool written) {
    I810Dev* d = dev_of(self);
    i810_mb(); // the write-combining buffers empty before the fence may change
    if (written) d->tex_dirty = true;
    fence_unpin(d, static_cast<uint32_t>(c.vram_off));
}

bool color_read(FbDev* self, const ColorSurf& c, const pipe::Rect& r, uint8_t* out, uint32_t pitch) {
    CpuRows rows;
    if (!color_cpu_begin(self, c, r, true, rows)) return false;
    for (uint32_t j = 0; j < r.h; ++j) {
        const volatile uint8_t* src = rows.at + size_t{j} * rows.pitch;
        uint8_t* dst = out + size_t{j} * pitch;
        for (uint32_t i = 0; i < r.w * 2u; ++i) dst[i] = src[i];
    }
    color_cpu_end(self, c, r, false);
    return true;
}

// Fills, copies and text of the blitter at the linear addresses of the fence
bool color_2d(FbDev* self, const ColorOp& op) {
    I810Dev* d = dev_of(self);
    const ColorSurf* dst = op.dst;
    if (!dst || self->hw_lost || (dst->tiling && !tiled_ok(*dst))) return false;
    if (!surface_fence(d, dst->vram_off, dst->tiling, dst->pitch, dst->height)) return false;
    const uint32_t off = static_cast<uint32_t>(dst->vram_off);
    switch (op.kind) {
    case ColorOpKind::kFill: return fill(d, off, dst->pitch, op.bytes, op.x, op.y, op.w, op.h, op.pixel);
    case ColorOpKind::kMono: return mono(d, off, dst->pitch, op.bytes, op.x, op.y, op.w, op.h, op.pixel, op.back, op.bits, op.bits_len);
    case ColorOpKind::kCopy: {
        const ColorSurf* src = op.src;
        if (!src || (src->tiling && !tiled_ok(*src)) || !surface_fence(d, src->vram_off, src->tiling, src->pitch, src->height)) return false;
        return copy(d, off, dst->pitch, op.x, op.y, static_cast<uint32_t>(src->vram_off), src->pitch, op.sx, op.sy, op.w, op.h, op.bytes);
    }
    }
    return false;
}

} // namespace

void init_tiles(I810Dev* d) {
    FbDev& b = d->base;
    b.color_layout = color_layout, b.color_show = color_show, b.color_cpu_begin = color_cpu_begin, b.color_cpu_end = color_cpu_end;
    b.color_read = color_read, b.color_2d = color_2d;
}

} // namespace fb::i810
