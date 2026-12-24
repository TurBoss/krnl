// VMware SVGA3D: colour BOs in the layout of the device and the display of them through screen target 0
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/vmware-svga/format.h"
#include "drivers/vmware-svga/svga.h"

namespace fb::svga {
namespace {

constexpr uint32_t kColorTiling = 1; // ColorSurf::tiling of a colour BO in the surface layout of the device

SysBo* bo_of(SvgaDev& d, const ColorSurf& s) { return s.tiling == kColorTiling ? bo_at(d, s.vram_off, s.bytes) : nullptr; }

bool shows(const SvgaDev& d, uint32_t fmt, uint32_t w, uint32_t h) {
    return d.gb.st_max_w && svga_scanout_fmt(fmt) && w <= d.gb.st_max_w && h <= d.gb.st_max_h;
}

// Linear rows of the layout of the device; the display can show 32-bit ones up to the screen target limits
bool color_layout(FbDev* self, ColorSurf& s) {
    SvgaDev& d = dev(self);
    const ResDesc r = color_desc(d, s.fmt, s.width, s.height);
    const uint32_t bytes = r.fmt ? res_bytes(r) : ~0u;
    if (!d.gb.ready || bytes == ~0u) return false;
    s.tiling = kColorTiling, s.pitch = res_pitch(r, 0), s.align = 64u << 10;
    s.bytes = (uint64_t{bytes} + kPage - 1) & ~uint64_t{kPage - 1};
    s.shows = (r.flags & kSurfScreenTarget) != 0;
    return true;
}

// vmwgfx_stdu.c:175-280: the target is defined at the size of the screen, bound to the surface and updated whole
bool color_show(FbDev* self, const ColorSurf& s, bool) {
    SvgaDev& d = dev(self);
    Gb& g = d.gb;
    SysBo* bo = bo_of(d, s);
    const ResDesc desc = color_desc(d, s.fmt, s.width, s.height);
    Res* r = bo && (desc.flags & kSurfScreenTarget) && s.width == self->width && s.height == self->height
                 ? res_get(d, *bo, desc)
                 : nullptr;
    if (!r || !res_use(d, *r)) return false;
    if (!g.st_on || g.st_w != s.width || g.st_h != s.height) {
        if (g.st_on) (void)put3d(d, false, kCmdDestroyGbScreentarget, 0u);
        if (!put3d(d, false, kCmdDefineGbScreentarget, 0u, s.width, s.height, 0u, 0u, kStFlagPrimary, 0u)) return false;
        d.wr(kRegEnable, kEnable | kEnableHide); // vmwgfx_drv.c:427
        g.st_on = true, g.st_w = s.width, g.st_h = s.height, g.st_sid = kInvalidId;
    }
    if (g.st_sid != r->sid && !put3d(d, false, kCmdBindGbScreentarget, 0u, r->sid, 0u, 0u)) return false;
    g.st_sid = r->sid, ++g.st_shows;
    return put3d(d, false, kCmdUpdateGbScreentarget, 0u, 0u, 0u, s.width, s.height) && cb_flush(d);
}

// The CPU works on the pages: what the device wrote comes back first, unless the CPU writes all of r
bool color_cpu_begin(FbDev* self, const ColorSurf& s, const gpu::pipe::Rect& r, bool keep, CpuRows& out) {
    SvgaDev& d = dev(self);
    SysBo* bo = bo_of(d, s);
    const uint32_t bpp = s.width ? s.pitch / s.width : 0;
    if (!bo || !bpp) return false;
    const bool whole = r.x == 0 && r.y == 0 && r.w == s.width && r.h == s.height;
    if (!(keep ? bo_cpu_read(d, *bo) : bo_cpu_write(d, *bo, !whole))) return false;
    out.at = bo->cpu + size_t{r.y} * s.pitch + size_t{r.x} * bpp, out.pitch = s.pitch;
    return true;
}

void color_cpu_end(FbDev* self, const ColorSurf& s, const gpu::pipe::Rect&, bool written) {
    SysBo* bo = bo_of(dev(self), s);
    if (bo && written) bo_cpu_wrote(*bo);
}

bool color_read(FbDev* self, const ColorSurf& s, const gpu::pipe::Rect& r, uint8_t* out, uint32_t pitch) {
    SvgaDev& d = dev(self);
    SysBo* bo = bo_of(d, s);
    const uint32_t bpp = s.width ? s.pitch / s.width : 0;
    if (!bo || !bpp || !bo_cpu_read(d, *bo)) return false;
    for (uint32_t y = 0; y < r.h; ++y)
        __builtin_memcpy(out + size_t{y} * pitch, bo->cpu + size_t{r.y + y} * s.pitch + size_t{r.x} * bpp, size_t{r.w} * bpp);
    return true;
}

// Only the frame buffer at offset 0 is in BAR 1: showing it ends the screen target
bool set_scanout(FbDev* self, uint32_t off, bool) {
    if (off) return false;
    display_legacy(dev(self));
    return true;
}

} // namespace

ResDesc color_desc(const SvgaDev& d, abi::PipeFmt fmt, uint32_t w, uint32_t h) {
    ResDesc r;
    r.fmt = svga_fmt(fmt), r.w = w, r.h = h;
    r.flags = kSurfBindRenderTarget | kSurfBindShaderResource | (shows(d, r.fmt, w, h) ? kSurfScreenTarget : 0u);
    if (!r.fmt || svga_depth_fmt(r.fmt) || !w || !h) r.fmt = 0;
    return r;
}

void display_legacy(SvgaDev& d) {
    Gb& g = d.gb;
    if (!g.st_on) return;
    (void)put3d(d, false, kCmdDestroyGbScreentarget, 0u);
    (void)cb_idle(d);
    d.wr(kRegEnable, kEnable);
    g.st_on = false, g.st_sid = kInvalidId;
    d.begin(kCmdUpdate);
    d.put(0), d.put(0), d.put(d.base.width), d.put(d.base.height);
    (void)fifo_commit(d);
}

void display_hooks(FbDev& b) {
    SvgaDev& d = dev(&b);
    d.gb.st_max_w = d.rd(kRegScreentargetMaxWidth), d.gb.st_max_h = d.rd(kRegScreentargetMaxHeight);
    b.color_layout = color_layout, b.color_show = color_show, b.color_cpu_begin = color_cpu_begin;
    b.color_cpu_end = color_cpu_end, b.color_read = color_read, b.hw_set_scanout = set_scanout;
}

} // namespace fb::svga
