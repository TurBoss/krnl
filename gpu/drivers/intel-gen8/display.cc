// Intel Gen8 to Gen11 display: keeps the firmware's mode and flips the primary plane within the pool
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "gen8.h"
#include "regs.h"

namespace fb::gen8 {

namespace {

constexpr uint32_t kPipes = 3;
constexpr uint32_t kFrameUs = 50000;
constexpr uint32_t kSurfAlignGen9 = 256 * 1024; // SKL, ICL PLANE_SURF: linear and X tiles

uint32_t rd(const Device& d, uint32_t r) { return d.rd(r + d.disp.pipe); }
void wr(const Device& d, uint32_t r, uint32_t v) { d.wr(r + d.disp.pipe, v); }

bool xrgb_linear(const Device& d, uint32_t ctl) {
    if (d.gen9()) return (ctl & (reg::kPlaneFormatGen9 | reg::kPlaneTilingGen9)) == reg::kFmtXrgb8888Gen9;
    return (ctl & (reg::kDspFormatGen8 | reg::kDspTiledGen8)) == reg::kFmtXrgb8888Gen8;
}

// PRI_STRIDE in bytes (BDW), PLANE_STRIDE in cache lines for linear surfaces (SKL)
uint32_t stride_bytes(const Device& d, uint32_t v) { return d.gen9() ? (v & 0x3ff) * 64 : v & 0xffc0; }

// Bytes the plane of pipe `at` reads, from its stride and the pipe's source height
uint64_t plane_bytes(const Device& d, uint32_t at) {
    const uint32_t src = d.rd(reg::kPipeSrc + at);
    return uint64_t{stride_bytes(d, d.rd(reg::kPlaneStride + at))} * ((src & 0xfff) + 1);
}

bool set_scanout_hook(FbDev* self, uint32_t vram_off, bool vsync) {
    Device& d = dev(self);
    if (vram_off % d.scanout_align || vram_off > d.vram_bytes || d.fb_bytes > d.vram_bytes - vram_off) return false;
    const uint32_t surf = d.pool + vram_off;
    wr(d, reg::kPlaneSurf, surf);
    d.disp.shown = vram_off;
    if (vsync) (void)d.wait_for([&] { return rd(d, reg::kPlaneSurfLive) == surf; }, kFrameUs);
    return true;
}

} // namespace

// The plane that shows the firmware's framebuffer becomes ours; the GGTT ranges the others read stay.
bool display_take(Device& d, uint32_t fb, gpu::Vec<GttRange>& used) {
    bool found = false;
    for (uint32_t p = 0; p < kPipes; ++p) {
        const uint32_t at = p * reg::kPipeStride, ctl = d.rd(reg::kPlaneCtl + at);
        if (!(ctl & reg::kPlaneEnable)) continue;
        const uint32_t surf = d.rd(reg::kPlaneSurf + at) & ~(kPage - 1);
        d.log("display: plane ", ctl, " surface ", surf);
        if (surf == fb && !found && xrgb_linear(d, ctl) && !d.rd(reg::kPlaneOffset + at)) {
            d.disp.pipe = at, found = true;
            continue;
        }
        if (!used.push({surf, surf + ((plane_bytes(d, at) + kPage - 1) & ~uint64_t{kPage - 1})}))
            return d.fail("display: out of memory");
    }
    if (!found) return d.fail("display: no linear XRGB8888 plane shows the firmware framebuffer");
    Display& s = d.disp;
    const uint32_t src = rd(d, reg::kPipeSrc);
    s.width = (src >> 16 & 0x1fff) + 1, s.height = (src & 0xfff) + 1;
    s.stride = stride_bytes(d, rd(d, reg::kPlaneStride));
    d.log("display: pipe ", s.pipe / reg::kPipeStride, " source size ", src);
    if (s.width != d.width || s.height != d.height || s.stride != d.pitch) return d.fail("display: plane differs from the firmware's mode");
    return true;
}

void display_hooks(Device& d) {
    d.scanout_align = d.gen9() ? kSurfAlignGen9 : kPage;
    d.hw_set_scanout = set_scanout_hook;
}

} // namespace fb::gen8
