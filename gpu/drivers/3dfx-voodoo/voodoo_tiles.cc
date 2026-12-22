// 3dfx Voodoo Banshee, Voodoo3 and VSA-100: colour and depth buffers in tiles (spec 17.3), CPU views of them and
// their scanout
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/3dfx-voodoo/voodoo_internal.h"

namespace fb::voodoo {

bool tiled_rows(VoodooDev* d, uint64_t base, uint32_t stride, uint32_t cpp, const pipe::Rect& r, uint8_t* out, uint32_t pitch, bool write) {
    if (!cpp || !r.w || !r.h || (r.x + r.w) * cpp > stride * kTileX || (base & (kTilePage - 1u)) ||
        base + tile_bytes(stride, r.y + r.h) > d->base.vram_bytes)
        return false;
    auto* vram = reinterpret_cast<volatile uint8_t*>(d->base.pixels) + base;
    for (uint32_t j = 0; j < r.h; ++j) {
        uint8_t* row = out + size_t{j} * pitch;
        for (uint32_t i = 0; i < r.w; ++i) px_io(vram + tile_at(stride, (r.x + i) * cpp, r.y + j), row + size_t{i} * cpp, cpp, write);
    }
    if (write) vd_mb();
    return true;
}

namespace {

// Colour buffers the 3D engine draws to, in tiles on an even page; the desktop shows them as they are
bool vd_color_layout(FbDev* self, ColorSurf& c) {
    const VoodooDev* d = dev_of(self);
    const bool fmt = c.fmt == PipeFmt::kB5G6R5Unorm || (is_vsa(d) && c.fmt == PipeFmt::kB8G8R8A8Unorm);
    if (!fmt || !c.width || !c.height || c.width > 2048 || c.height > 2048) return false;
    const uint32_t tiles = tile_stride(c.width, pipe::fmt_info(c.fmt).bytes);
    c.tiling = kTiling, c.pitch = tiles * kTileX, c.align = 2 * kTilePage, c.bytes = tile_bytes(tiles, c.height), c.shows = true;
    return true;
}

bool vd_color_show(FbDev* self, const ColorSurf& c, bool vsync) {
    VoodooDev* d = dev_of(self);
    if (pipe::fmt_info(c.fmt).bytes != self->bpp / 8u || c.width != self->width || c.height < self->height || c.vram_off > 0xffffffu) return false;
    if (c.tiling == kTiling) return show_tiled(d, static_cast<uint32_t>(c.vram_off), c.pitch / kTileX, vsync);
    return !c.tiling && c.pitch == self->pitch && vd_set_scanout(self, static_cast<uint32_t>(c.vram_off), vsync);
}

bool vd_color_cpu_begin(FbDev* self, const ColorSurf& c, const pipe::Rect& r, bool keep, CpuRows& out) {
    VoodooDev* d = dev_of(self);
    const uint32_t cpp = pipe::fmt_info(c.fmt).bytes;
    if (c.tiling != kTiling || !r.w || !r.h || !d->view.resize(size_t{r.w} * r.h * cpp)) return false;
    vd_wait_idle(self);
    if (keep && !tiled_rows(d, c.vram_off, c.pitch / kTileX, cpp, r, d->view.data(), r.w * cpp, false)) return false;
    out.at = d->view.data(), out.pitch = r.w * cpp;
    return true;
}

void vd_color_cpu_end(FbDev* self, const ColorSurf& c, const pipe::Rect& r, bool written) {
    VoodooDev* d = dev_of(self);
    const uint32_t cpp = pipe::fmt_info(c.fmt).bytes;
    if (!written || d->view.size() < size_t{r.w} * r.h * cpp) return;
    d->tex_dirty = true;
    tiled_rows(d, c.vram_off, c.pitch / kTileX, cpp, r, d->view.data(), r.w * cpp, true);
}

bool vd_color_read(FbDev* self, const ColorSurf& c, const pipe::Rect& r, uint8_t* out, uint32_t pitch) {
    VoodooDev* d = dev_of(self);
    if (c.tiling != kTiling) return false;
    vd_wait_idle(self);
    return tiled_rows(d, c.vram_off, c.pitch / kTileX, pipe::fmt_info(c.fmt).bytes, r, out, pitch, false);
}

uint64_t vd_pipe_zs_size(FbDev* self, PipeFmt f, uint32_t w, uint32_t h, uint32_t) {
    const VoodooDev* d = dev_of(self);
    return d->tile_zs ? zs_bytes(f, is_vsa(d), w, h) : 0;
}

bool vd_set(FbDev* self, const char* key, size_t len, uint32_t value) {
    if (len == 7 && !__builtin_memcmp(key, "tile_zs", 7)) return dev_of(self)->tile_zs = value != 0, true;
    return false;
}

} // namespace

void init_tiles(VoodooDev* d) {
    FbDev& b = d->base;
    b.color_layout = vd_color_layout, b.color_show = vd_color_show, b.color_cpu_begin = vd_color_cpu_begin, b.color_cpu_end = vd_color_cpu_end;
    b.color_read = vd_color_read, b.color_2d = vd_color_2d, b.pipe_zs_size = vd_pipe_zs_size, b.hw_set = vd_set;
}

} // namespace fb::voodoo
