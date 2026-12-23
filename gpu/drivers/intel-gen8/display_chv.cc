// Intel CHV/BSW display: adopts the firmware's primary plane and flips it at the firmware's timing
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// The public CHV PRM documents no display engine; registers and rules follow Linux 7.3 i915 (display/).

#include "dpio_chv.h"
#include "regs.h"
#include "drivers/intel-common/gmbus.h"

namespace fb::gen8 {

namespace {

constexpr uint32_t kPipes = 3, kSprites = 2;
constexpr uint32_t kFrameUs = 50000;
// vlv_plane_min_alignment (i9xx_plane.c:814): 128 KiB for linear, 256 KiB with VT-d; the larger one serves both
constexpr uint32_t kSurfAlign = 256 * 1024;
constexpr uint32_t kXTileRows = 8; // intel_fb_align_height for X tiles

uint32_t rd(const Device& d, uint32_t base, uint32_t r) { return d.rd(reg::kVlvBase + base + r); }

uint64_t page_up(uint64_t v) { return (v + kPage - 1) & ~uint64_t{kPage - 1}; }

// Bytes from the surface address a plane reads: linear offset plus rows, X tiles in whole tile rows
uint64_t plane_span(uint32_t stride, uint32_t rows, uint32_t linoff, uint32_t tileoff, bool tiled) {
    if (!tiled) return linoff + uint64_t{stride} * rows;
    const uint32_t y = (tileoff >> 16) + rows;
    return uint64_t{stride} * ((y + kXTileRows - 1) / kXTileRows * kXTileRows);
}

bool keep(Device& d, gpu::Vec<GttRange>& used, uint32_t surf, uint64_t bytes, const char* what) {
    d.log(what, surf, " bytes ", bytes);
    return used.push({surf, surf + page_up(bytes)}) || d.fail("display: out of memory");
}

// Cursor bytes by CURCNTR mode (intel_cursor_regs.h:33-41); an unknown mode counts as the largest
uint64_t cursor_bytes(uint32_t mode) {
    switch (mode & 7) {
    case 2: return 128 * 128 * 4;
    case 7: return 64 * 64 * 4;
    case 4: return 64 * 64 * 2 / 8;
    default: return 256 * 256 * 4;
    }
}

// Sprites and cursor of a pipe; their memory stays out of the pool
bool keep_others(Device& d, uint32_t p, gpu::Vec<GttRange>& used) {
    for (uint32_t s = 0; s < kSprites; ++s) {
        const uint32_t at = (2 * p + s) * reg::kSpStep, ctl = rd(d, at, reg::kSpCntr);
        if (!(ctl & reg::kSpEnable)) continue;
        const uint32_t rows = (rd(d, at, reg::kSpSize) >> 16) + 1;
        const uint64_t bytes = plane_span(rd(d, at, reg::kSpStride) & ~63u, rows, rd(d, at, reg::kSpLinOff),
                                          rd(d, at, reg::kSpTileOff), ctl & reg::kSpTiled);
        if (!keep(d, used, rd(d, at, reg::kSpSurf) & ~(kPage - 1), bytes, "display: sprite at ")) return false;
    }
    const uint32_t cur = reg::kChvCursorOff[p], mode = rd(d, cur, reg::kCurCntr) & reg::kCurModeMask;
    return !mode || keep(d, used, rd(d, cur, reg::kCurBase) & ~(kPage - 1), cursor_bytes(mode), "display: cursor at ");
}

bool primary_is_fb(const Device& d, uint32_t p, uint32_t ctl, uint32_t fb) {
    const uint32_t at = reg::kChvPipeOff[p];
    const uint32_t layout = reg::kDspFormatGen8 | reg::kDspTiledGen8 | reg::kDspRotate180 | (p == 1 ? reg::kDspMirror : 0u);
    return (ctl & layout) == reg::kDspFmtXrgb8888 && (rd(d, at, reg::kPlaneSurf) & ~(kPage - 1)) == fb &&
           !rd(d, at, reg::kDspLinOff) && !rd(d, at, reg::kDspTileOff) && (rd(d, at, reg::kPipeConf) & reg::kTransEnable);
}

uint32_t pipe_index(const Display& s) {
    uint32_t p = 0;
    while (p + 1 < kPipes && reg::kVlvBase + reg::kChvPipeOff[p] != s.pipe) ++p;
    return p;
}

// PLL readout through the DPIO sideband, the port clock for the log (intel_dpll.c:544 chv_crtc_clock_get)
void log_pll(const Device& d, uint32_t p) {
    ChvDpll c;
    if (!chv_pll_read(d, p, c)) return d.log("display: PLL off or not readable, DSI or sideband timeout");
    d.log("display: PLL m2 ", c.m2, " p1 p2 ", c.p1 << 8 | c.p2);
    d.log("display: PLL vco kHz ", c.vco_khz, " port clock kHz ", c.port_khz);
}

bool set_scanout_hook(FbDev* self, uint32_t vram_off, bool vsync) {
    Device& d = dev(self);
    const uint64_t surf = uint64_t{d.pool} + vram_off;
    if ((vram_off && surf % d.scanout_align) || vram_off > d.vram_bytes || d.fb_bytes > d.vram_bytes - vram_off) return false;
    d.wr(d.disp.pipe + reg::kPlaneSurf, static_cast<uint32_t>(surf)); // arms the plane for the next vertical blank
    d.shown = vram_off;
    if (vsync) (void)d.wait_for([&] { return d.rd(d.disp.pipe + reg::kPlaneSurfLive) == surf; }, kFrameUs);
    return true;
}

} // namespace

// The enabled primary plane that shows the firmware framebuffer as linear XRGB8888 becomes ours; the GGTT ranges
// of all other enabled planes, sprites and cursors stay. found = false: no such plane, used holds nothing.
bool chv_display_take(Device& d, uint32_t fb, gpu::Vec<GttRange>& used, bool& found) {
    found = false;
    Display& s = d.disp;
    s = Display{};
    uint32_t ours = kPipes;
    for (uint32_t p = 0; p < kPipes; ++p) {
        if (!keep_others(d, p, used)) return false;
        const uint32_t at = reg::kChvPipeOff[p], ctl = rd(d, at, reg::kPlaneCtl);
        if (!(ctl & reg::kPlaneEnable)) continue;
        const uint32_t surf = rd(d, at, reg::kPlaneSurf) & ~(kPage - 1), stride = rd(d, at, reg::kPlaneStride) & ~63u;
        d.log("display: plane ", ctl, " surface ", surf);
        if (ours == kPipes && primary_is_fb(d, p, ctl, fb)) {
            ours = p;
            continue;
        }
        const uint32_t rows = (rd(d, reg::kChvTransOff[p], reg::kPipeSrc) & 0xffff) + 1;
        const uint64_t bytes = plane_span(stride, rows, rd(d, at, reg::kDspLinOff), rd(d, at, reg::kDspTileOff), ctl & reg::kDspTiledGen8);
        if (!keep(d, used, surf, bytes, "display: plane at ")) return false;
    }
    if (ours == kPipes) {
        used.clear();
        d.log("display: no CHV plane shows the firmware framebuffer");
        return true;
    }
    const uint32_t trans = reg::kChvTransOff[ours], src = rd(d, trans, reg::kPipeSrc);
    const uint32_t w = (src >> 16) + 1, h = (src & 0xffff) + 1, stride = rd(d, reg::kChvPipeOff[ours], reg::kPlaneStride) & ~63u;
    d.log("display: pipe ", ours, " source size ", src);
    if (w != d.width || h != d.height || stride != d.pitch) {
        used.clear();
        d.log("display: CHV plane differs from the firmware's mode, stride ", stride);
        return true;
    }
    s.pipe = reg::kVlvBase + reg::kChvPipeOff[ours], s.index = ours, s.trans = reg::kVlvBase + trans;
    s.width = w, s.height = h, s.stride = stride;
    s.active_w = (d.rd(s.trans + reg::kHtotal) & 0xffff) + 1, s.active_h = (d.rd(s.trans + reg::kVtotal) & 0xffff) + 1;
    s.max_w = w, s.max_h = h;
    d.log("display: active size ", uint64_t{s.active_w} << 16 | s.active_h);
    const uint32_t pfit = d.rd(reg::kVlvBase + reg::kPfitControl);
    if ((pfit & reg::kPfitEnable) && (pfit >> reg::kPfitPipeShift & 3) == ours) d.log("display: the panel fitter scales the pipe ", pfit);
    log_pll(d, ours);
    found = true;
    return true;
}

// GMBUS pin of the enabled HDMI port that the pipe feeds, 0 for none
uint32_t chv_ddc_pin(const Device& d) {
    for (uint32_t i = 0; i < 3; ++i) {
        const uint32_t v = d.rd(reg::kVlvBase + reg::kChvHdmi[i]);
        if ((v & reg::kChvPortEnable) && (v >> reg::kChvPipeSelShift & 3) == d.disp.index) return reg::kChvHdmiPin[i];
    }
    return 0;
}

// Flips only: the GMCH panel fitter changes only with the pipe off (intel_pfit.c:686), so no smaller sources
void chv_display_hooks(Device& d) {
    const Display& s = d.disp;
    if (!s.max_w) return d.log("display: CHV keeps the firmware's scanout");
    display_edid(d, intel::kGmbusVlv, chv_ddc_pin(d));
    d.scanout_align = kSurfAlign;
    d.hw_set_scanout = set_scanout_hook;
    if (d.pool % kSurfAlign) d.log("display: pool start below the surface alignment, flips only to offsets it allows ", d.pool);
    d.log("display: CHV flips on pipe ", pipe_index(s));
}

} // namespace fb::gen8
