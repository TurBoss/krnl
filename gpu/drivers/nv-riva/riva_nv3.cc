// NVIDIA RIVA 128 / 128ZX (NV03): probe, instance memory and objects, PIO submission, mode setting with the NV3 PLL and
// display FIFO arbitration, 2D fills and copies
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/nv-riva/riva_nv3.h"

#include "common/klog.h"
#include "drivers/common/edid.h"
#include "drivers/common/vga_crtc.h"
#include "drivers/common/vga_io.h"

namespace fb::riva::nv3 {

Nv3 g_nv3;

namespace {

constexpr uint32_t kMaxClock = 256000; // VCO and pixel clock (rivafb MaxVClockFreqKHz)
constexpr uint32_t kMaxXY = 0x7fff;

uint32_t inst_r(uint32_t at) { return r32(g_nv3.pramin, at); }

// The hardware searches only the two entries of the bucket of a handle
bool ramht_insert(RivaDev* d, uint32_t handle, uint32_t ctx) {
    const uint32_t bucket = ramht_bucket(handle); // channel 0
    for (uint32_t w = 0; w < kRamhtWays; ++w) {
        const uint32_t at = kRamht + (bucket * kRamhtWays + w) * 8;
        if (inst_r(at + 4)) continue;
        nv3_inst_w(d, at, handle), nv3_inst_w(d, at + 4, ctx);
        return true;
    }
    return false;
}

// Objects with their context words in instance memory: no method needs the software of the vendor
bool make_objects(RivaDev* d) {
    Nv3& n = g_nv3;
    for (uint32_t at = 0; at < kPraminBytes; at += 4) nv3_inst_w(d, at, 0);
    const uint32_t pages = d->vram >> 12;
    nv3_inst_w(d, kDmaVram, n.tex_bus ? kDmaPciDw0 : kDmaVramDw0), nv3_inst_w(d, kDmaVram + 4, d->vram - 1);
    for (uint32_t i = 0; i < pages; ++i) nv3_inst_w(d, kDmaVram + 8 + 4 * i, (n.tex_bus + (i << 12)) | kPtePresent);
    nv3_inst_w(d, kDmaVram + 8 + 4 * pages, kPteEnd);
    struct Def {
        uint32_t hwclass, cw;
    };
    static constexpr Def kDefs[kObjCount] = {
        {kHwSurf, surf_cw(0)}, {kHwSurf, surf_cw(1)}, {kHwSurf, surf_cw(2)}, {kHwSurf, surf_cw(3)}, {kHwRop, kCw2d},
        {kHwPattern, kCwPattern}, {kHwClip, kCw2d}, {kHwGdi, kCw2d}, {kHwBlit, kCw2d}, {kHwRect, kCwRectZ | kFmtY16}, {kHwD3d, kCwD3d},
    };
    uint32_t at = (kDmaVram + 12 + 4 * pages + 15) & ~15u;
    for (uint32_t i = 0; i < kObjCount; ++i, at += 16) {
        if (at + 16 > kPraminBytes) return false;
        n.unit[i] = at >> 4;
        nv3_inst_w(d, at, kDefs[i].cw);
        nv3_inst_w(d, at + 4, i == kOD3d ? kDmaVram >> 4 : 0u); // the texture DMA object
        if (!ramht_insert(d, kHandle + i, ramht_ctx(kDefs[i].hwclass, n.unit[i]))) return false;
    }
    n.obj_end = at;
    return true;
}

// rivafb nv3TablePFIFO with the instance memory of this driver: channel 0 by PIO into CACHE1
void start_fifo(RivaDev* d) {
    wr(d, kFifoCaches, 0), wr(d, kCache1Push0, 0), wr(d, kCache1Pull0, 0), wr(d, kCache1Pull1, 0);
    wr(d, kCache1Push1, 0), wr(d, kCache1DmaPush, 0), wr(d, kCache0Push0, 0), wr(d, kCache0Pull0, 0);
    wr(d, kFifoRamht, kRamht), wr(d, kFifoRamro, kRamro), wr(d, kFifoRamfc, kRamfc);
    wr(d, kCache1Put, 0), wr(d, kCache1Get, 0), wr(d, kRunoutPut, 0), wr(d, kRunoutGet, 0), wr(d, kRunoutStatus, 0);
    for (uint32_t s = 0; s < 8; ++s) wr(d, kCache1Ctx + 0x10 * s, 0);
    wr(d, kFifoIntrEn, 0), wr(d, kFifoIntr, ~0u);
    wr(d, kCache1Push0, 1), wr(d, kCache1Pull0, 1), wr(d, kFifoCaches, 1);
}

// rivafb nv3TablePGRAPH, the channel 0 current and the defaults of the vendor for a new channel; interrupts masked
void start_graph(RivaDev* d) {
    wr(d, kGrDebug0, 0x1230001f), wr(d, kGrDebug1, 0x10113000), wr(d, kGrDebug2, 0x1131f101), wr(d, kGrDebug3, 0x0100f531);
    wr(d, kGrCtxSwitch, 0), wr(d, kGrCtxUser, 0);
    for (uint32_t i = 0; i < 8; ++i) wr(d, kGrCtxCache + 4 * i, 0);
    wr(d, 0x4006a0, 0), wr(d, 0x401100, ~0u), wr(d, 0x401200, 1), wr(d, 0x400680, 0), wr(d, 0x400688, 0);
    wr(d, 0x400628, ~0u), wr(d, 0x400640, 0), wr(d, 0x400508, 0), wr(d, 0x400550, 0), wr(d, 0x400558, 0);
    wr(d, 0x400554, 0x3fff07ff), wr(d, 0x40055c, 0x3fff07ff);
    wr(d, 0x400544, kMaxXY), wr(d, 0x400548, kMaxXY), wr(d, 0x400568, kMaxXY), wr(d, 0x40056c, kMaxXY), wr(d, 0x401400, ~0u);
    wr(d, kGrCtxCtl, 0x10010100);
    wr(d, kGrIntrEn, 0), wr(d, kGrIntrEn1, 0), wr(d, kGrIntr, ~0u), wr(d, kGrIntr1, ~0u);
    wr(d, kGrSurfFormat, 0);
    wr(d, kGrFifo, 1);
}

// Objects on their subchannels, the raster operation, a solid pattern and the clip of the whole space
void start_channel(RivaDev* d) {
    Nv3& n = g_nv3;
    n.free = 0, n.cpp2d = 0, n.clip_pt = n.clip_sz = ~0u, n.d3d_valid = false;
    for (uint32_t& b : n.bound) b = kObjCount;
    for (Nv3Slot& s : n.slot) s = {};
    nv3_bind(d, kScRop, kORop), nv3_mthd(d, kScRop, kRopRop, kRopCopy);
    nv3_bind(d, kScPattern, kOPattern), nv3_mthd(d, kScPattern, kPatShape, 0);
    for (uint32_t i = 0; i < 4; ++i) nv3_mthd(d, kScPattern, kPatColor0 + 4 * i, ~0u);
    nv3_bind(d, kScClip, kOClip), nv3_bind(d, kScGdi, kOGdi), nv3_bind(d, kScBlit, kOBlit), nv3_bind(d, kScRect, kORect), nv3_bind(d, kScD3d, kOD3d);
    nv3_set_clip(d, 0, 0, kMaxXY, kMaxXY);
}

// --- 2D ---

bool usable(RivaDev* d, const Target2d& t, uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    if (d->dead || !w || !h || (t.cpp != 2 && t.cpp != 4) || t.off % t.cpp || !t.pitch || t.pitch & 15 || t.pitch > kMaxPitch) return false;
    const uint32_t sx = (t.off & 15) / t.cpp;
    return sx + x + w <= kMaxXY && y + h <= kMaxXY && uint64_t{t.off} + uint64_t{y + h - 1} * t.pitch + (x + w) * t.cpp <= vram_usable(d);
}

// The colour format of the 2D objects follows the pixels: their context words, with the engine idle
void format_2d(RivaDev* d, uint32_t cpp) {
    Nv3& n = g_nv3;
    if (n.cpp2d == cpp) return;
    const uint32_t f = cpp == 4 ? kFmtX8R8G8B8 : kFmtX1R5G5B5;
    nv3_inst_w(d, n.unit[kOGdi] << 4, kCw2d | f), nv3_inst_w(d, n.unit[kOBlit] << 4, kCw2d | f), nv3_inst_w(d, n.unit[kOPattern] << 4, kCwPattern | f);
    n.cpp2d = cpp;
}
Nv3Surf surf_of(uint32_t cpp) { return cpp == 4 ? Nv3Surf::k32 : Nv3Surf::k16; }

uint32_t pll_khz(uint32_t pll, uint32_t crystal) {
    const uint32_t m = pll & 0xffu, n = pll >> 8 & 0xffu, p = pll >> 16 & 0x0fu;
    return m ? (n * crystal / m) >> p : 0;
}

// --- display FIFO arbitration: the simulation of rivafb (nv3_iterate, nv3_arb, nv3_get_param), without video ---

struct ArbInfo {
    int64_t gdrain = 0, vdrain = 0, mdrain = 0;
    int gburst = 0, vburst = 0;
    bool vid_en = false, gr_en = true;
    int wcmocc = 0, wcgocc = 0, wcvocc = 0, wcvlwm = 0, wcglwm = 0, by_gfacc = 0;
    bool vid_once = false, gr_once = false, first_v = false, first_g = false, first_m = false;
    int vocc = 0, gocc = 0, mocc = 0, cur = 0, priority = 0;
    bool converged = false;
};
struct ArbSim {
    int64_t pclk, mclk;
    int width = 128, page_miss = 11, latency = 9;
    bool aligned = true, mp = false, gr_during_vid = false;
};
struct ArbFifo {
    int glwm = 0, vlwm = 0, gburst = 0, vburst = 0;
};
constexpr int kVideo = 0, kGraphics = 1, kMport = 2, kEngine = 3;
constexpr int kGfifoSize = 320, kMfifoSize = 120, kVfifoSize = 256;
int iabs(int64_t v) { return static_cast<int>(v < 0 ? -v : v); }

void arb_iterate(ArbInfo& a, const ArbSim& s) {
    const int64_t bw = s.width / 8, mburst = 32, vmisses = 2, gmisses = 2, mmisses = 2;
    int vlwm = 0, glwm = 0, vfsize = 0, gfsize = 0, iter = 0, cur = a.cur;
    for (;;) {
        int64_t ns;
        if (a.vid_en) {
            if (a.wcvocc > a.vocc) a.wcvocc = a.vocc;
            if (a.wcvlwm > vlwm) a.wcvlwm = vlwm;
            ns = 1000000 * a.vburst / bw / s.mclk;
            vfsize = static_cast<int>(a.wcvlwm - a.vburst + ns * a.vdrain / 1000000);
        }
        if (s.mp && a.wcmocc > a.mocc) a.wcmocc = a.mocc;
        if (a.gr_en) {
            if (a.wcglwm > glwm) a.wcglwm = glwm;
            if (a.wcgocc > a.gocc) a.wcgocc = a.gocc;
            ns = 1000000 * (a.gburst / bw) / s.mclk;
            gfsize = static_cast<int>(a.wcglwm - a.gburst + ns * a.gdrain / 1000000);
        }
        const int mfsize = 0;
        int next;
        const bool v = a.vid_en && a.vocc < 0 && !a.vid_once, g = a.gr_en && a.gocc < 0 && !a.gr_once, m = a.mocc < 0;
        if (!s.gr_during_vid && a.vid_en) {
            if (v) next = kVideo;
            else if (m) next = kMport;
            else if (a.gocc < a.by_gfacc) next = kGraphics;
            else return;
        } else if (a.priority == kVideo) {
            if (v) next = kVideo;
            else if (g) next = kGraphics;
            else if (m) next = kMport;
            else return;
        } else if (a.priority == kGraphics) {
            if (g) next = kGraphics;
            else if (v) next = kVideo;
            else if (m) next = kMport;
            else return;
        } else {
            if (m) next = kMport;
            else if (g) next = kGraphics;
            else if (v) next = kVideo;
            else return;
        }
        const int last = cur;
        cur = next, ++iter;
        int misses;
        if (cur == kVideo) {
            misses = last == cur ? 0 : a.first_v ? static_cast<int>(vmisses) : 1;
            a.first_v = false;
            if (last != cur) vlwm = static_cast<int>(a.vocc - 1000000 * (vmisses * s.page_miss + s.latency) / s.mclk * a.vdrain / 1000000);
            ns = 1000000 * (misses * s.page_miss + a.vburst) / bw / s.mclk;
            a.vocc = static_cast<int>(a.vocc + a.vburst - ns * a.vdrain / 1000000);
            a.gocc = static_cast<int>(a.gocc - ns * a.gdrain / 1000000);
            a.mocc = static_cast<int>(a.mocc - ns * a.mdrain / 1000000);
        } else if (cur == kGraphics) {
            misses = last == cur ? 0 : a.first_g ? static_cast<int>(gmisses) : 1;
            a.first_g = false;
            if (last != cur) glwm = static_cast<int>(a.gocc - 1000000 * (gmisses * s.page_miss + s.latency) / s.mclk * a.gdrain / 1000000);
            ns = 1000000 * (misses * s.page_miss + a.gburst / bw) / s.mclk;
            a.vocc = static_cast<int>(a.vocc - ns * a.vdrain / 1000000);
            a.gocc = static_cast<int>(a.gocc + a.gburst - ns * a.gdrain / 1000000);
            a.mocc = static_cast<int>(a.mocc - ns * a.mdrain / 1000000);
        } else {
            misses = last == cur ? 0 : a.first_m ? static_cast<int>(mmisses) : 1;
            a.first_m = false;
            ns = 1000000 * (misses * s.page_miss + mburst / bw) / s.mclk;
            a.vocc = static_cast<int>(a.vocc - ns * a.vdrain / 1000000);
            a.gocc = static_cast<int>(a.gocc - ns * a.gdrain / 1000000);
            a.mocc = static_cast<int>(a.mocc + mburst - ns * a.mdrain / 1000000);
        }
        if (iter > 100) return void(a.converged = false);
        ns = 1000000 * a.gburst / bw / s.mclk;
        int64_t tmp = ns * a.gdrain / 1000000;
        if (iabs(a.gburst) + ((iabs(a.wcglwm) + 16) & ~0x7) - tmp > kGfifoSize) return void(a.converged = false);
        ns = 1000000 * a.vburst / bw / s.mclk;
        tmp = ns * a.vdrain / 1000000;
        if (iabs(a.vburst) + (iabs(a.wcvlwm + 32) & ~0xf) - tmp > kVfifoSize) return void(a.converged = false);
        if (iabs(a.gocc) > kGfifoSize || iabs(a.vocc) > kVfifoSize || iabs(a.mocc) > kMfifoSize || iabs(vfsize) > kVfifoSize || iabs(gfsize) > kGfifoSize ||
            iabs(mfsize) > kMfifoSize)
            return void(a.converged = false);
    }
}

bool arb_run(ArbFifo& r, const ArbSim& s, ArbInfo& a) {
    const int64_t bw = s.width / 8, refresh = 2 * (s.mclk / s.pclk) + 5, gmisses = s.aligned ? 2 : 3, eburst = s.width;
    if (!s.mclk) return false;
    a.by_gfacc = static_cast<int>(1000000 * (gmisses * s.page_miss + s.latency) / s.mclk * a.gdrain / 1000000);
    a.wcmocc = a.wcgocc = a.wcvocc = a.wcvlwm = a.wcglwm = 0;
    a.converged = true;
    const int64_t ens = 1000000 * (s.page_miss + eburst / bw + refresh) / s.mclk;
    a.mocc = s.mp ? static_cast<int>(-ens * a.mdrain / 1000000) : 0;
    a.vocc = a.vid_en ? static_cast<int>(-ens * a.vdrain / 1000000) : 0;
    a.gocc = a.gr_en ? static_cast<int>(-ens * a.gdrain / 1000000) : 0;
    a.cur = kEngine, a.first_v = a.first_g = a.first_m = true;
    arb_iterate(a, s);
    if (a.gr_en) {
        a.first_v = true, a.first_g = false, a.first_m = true;
        const int64_t gns = 1000000 * (gmisses * s.page_miss + a.gburst / bw + refresh) / s.mclk;
        a.gocc = static_cast<int>(a.gburst - gns * a.gdrain / 1000000);
        a.vocc = a.vid_en ? static_cast<int>(-gns * a.vdrain / 1000000) : 0;
        a.mocc = s.mp ? static_cast<int>(-gns * a.mdrain / 1000000) : 0;
        a.cur = kGraphics;
        arb_iterate(a, s);
    }
    if (a.converged) {
        r.glwm = iabs(a.wcglwm) + 16, r.vlwm = iabs(a.wcvlwm) + 32, r.gburst = a.gburst, r.vburst = a.vburst;
        if (r.vlwm > 160) {
            r = {256, 128, 64, 64};
            a.converged = false;
            return false;
        }
        if (r.vlwm > 128) r.vlwm = 128;
        return true;
    }
    r = {256, 128, 64, 64};
    return false;
}

} // namespace

// --- submission ---

bool nv3_idle(RivaDev* d) { return (rd(d, kCache1Status) & kCache1Empty) && !(rd(d, kGrStatus) & 1u); }

void nv3_wait_idle(FbDev* self) {
    RivaDev* d = dev_of(self);
    (void)wait_for(d, nv3_idle, "idle");
}

// Writes no more than FREE last reported; never reads a method address
void nv3_mthd(RivaDev* d, uint32_t subc, uint32_t mthd, uint32_t v) {
    Nv3& n = g_nv3;
    if (d->dead) return;
    if (n.free < 4 && !wait_for(d, [](RivaDev* x) { return (g_nv3.free = rd(x, kUser + kUserFree) & kFifoBytes) >= 4; }, "PIO FIFO")) return;
    wr(d, kUser + subc * kSubcStride + mthd, v);
    n.free -= 4, ++d->words;
}

void nv3_bind(RivaDev* d, uint32_t subc, uint32_t obj) {
    if (g_nv3.bound[subc] == obj) return;
    nv3_mthd(d, subc, kMthdObject, kHandle + obj);
    g_nv3.bound[subc] = obj;
}

// Instance memory changes only while the engine is idle
void nv3_inst_w(RivaDev* d, uint32_t at, uint32_t v) {
    if (!nv3_idle(d)) nv3_wait_idle(&d->base);
    w32(g_nv3.pramin, at, v);
}

// Format, pitch and offset of a surface slot: the 2D slots by register like rivafb, the 3D ones by the surface methods
// of the vendor; the pitch is the software method the vendor turns into the register
void nv3_slot(RivaDev* d, uint32_t slot, uint32_t off, uint32_t pitch, Nv3Surf fmt) {
    Nv3& n = g_nv3;
    Nv3Slot& s = n.slot[slot];
    if (s.fmt != fmt) {
        if (slot < kSlotColor) { // the other nibbles are of the surface methods
            const uint32_t code = (fmt == Nv3Surf::k32 ? kSf32 : kSf16) | kSfValid;
            nv3_wait_idle(&d->base);
            wr(d, kGrSurfFormat, (rd(d, kGrSurfFormat) & ~(0xfu << 4 * slot)) | code << 4 * slot);
        } else {
            nv3_bind(d, kScSurf, kOSurf0 + slot);
            nv3_mthd(d, kScSurf, kSurfFormat, fmt == Nv3Surf::kY16 ? kSurfY16 : kSurfX1R5G5B5);
        }
        s.fmt = fmt;
    }
    if (s.pitch != pitch) {
        nv3_wait_idle(&d->base);
        wr(d, kGrSurfPitch + 4 * slot, pitch);
        s.pitch = pitch;
    }
    if (s.off != off) {
        nv3_bind(d, kScSurf, kOSurf0 + slot);
        nv3_mthd(d, kScSurf, kSurfOffset, off);
        s.off = off;
    }
}

void nv3_set_clip(RivaDev* d, uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    Nv3& n = g_nv3;
    const uint32_t pt = y << 16 | x, sz = h << 16 | w;
    if (n.clip_pt == pt && n.clip_sz == sz) return;
    nv3_mthd(d, kScClip, kClipPoint, pt), nv3_mthd(d, kScClip, kClipSize, sz);
    n.clip_pt = pt, n.clip_sz = sz;
}

// --- 2D: GDI rectangles and the image blit through the raster operation SRCCOPY ---

bool nv3_fill(RivaDev* d, const Target2d& t, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t value) {
    if (!usable(d, t, x, y, w, h)) return false;
    x += (t.off & 15) / t.cpp;
    format_2d(d, t.cpp);
    nv3_slot(d, kSlotDst, t.off & ~15u, t.pitch, surf_of(t.cpp));
    nv3_set_clip(d, 0, 0, kMaxXY, kMaxXY);
    nv3_mthd(d, kScGdi, kGdiColor1, t.cpp == 4 ? value : value & 0x7fffu);
    nv3_mthd(d, kScGdi, kGdiRect, x << 16 | y), nv3_mthd(d, kScGdi, kGdiRect + 4, w << 16 | h);
    ++d->fills;
    return true;
}

// Overlapping copies within a surface are ordered by the blit (rivafb scrolls with it)
bool nv3_copy(RivaDev* d, const Target2d& dst, uint32_t dx, uint32_t dy, const Target2d& src, uint32_t sx, uint32_t sy, uint32_t w, uint32_t h) {
    if (!usable(d, dst, dx, dy, w, h) || !usable(d, src, sx, sy, w, h) || dst.cpp != src.cpp) return false;
    dx += (dst.off & 15) / dst.cpp, sx += (src.off & 15) / src.cpp;
    format_2d(d, dst.cpp);
    nv3_slot(d, kSlotDst, dst.off & ~15u, dst.pitch, surf_of(dst.cpp));
    nv3_slot(d, kSlotSrc, src.off & ~15u, src.pitch, surf_of(src.cpp));
    nv3_set_clip(d, 0, 0, kMaxXY, kMaxXY);
    nv3_mthd(d, kScBlit, kBlitPointIn, sy << 16 | sx), nv3_mthd(d, kScBlit, kBlitPointOut, dy << 16 | dx);
    nv3_mthd(d, kScBlit, kBlitSize, h << 16 | w);
    ++d->blits;
    return true;
}

// 16 bit words as they are: the depth clear of the vendor, a rectangle in Y16 into the 3D colour slot
bool nv3_clear_y16(RivaDev* d, uint32_t off, uint32_t pitch, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint16_t value) {
    const Target2d t{off, pitch, 2};
    if (!usable(d, t, x, y, w, h)) return false;
    x += (off & 15) / 2;
    nv3_slot(d, kSlotColor, off & ~15u, pitch, Nv3Surf::kY16);
    nv3_set_clip(d, 0, 0, kMaxXY, kMaxXY);
    nv3_mthd(d, kScRect, kRectColor, value);
    nv3_mthd(d, kScRect, kRectPoint, y << 16 | x), nv3_mthd(d, kScRect, kRectSize, h << 16 | w);
    ++d->fills;
    return true;
}

namespace {

bool hw_fill_rect(FbDev* self, uint32_t off, uint32_t pitch_px, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t rgb) {
    const uint32_t cpp = self->bpp / 8;
    return nv3_fill(dev_of(self), {off, pitch_px * cpp, cpp}, x, y, w, h, rgb);
}
bool hw_blit_2d(FbDev* self, uint32_t dst, uint32_t src, uint32_t pitch_px, uint32_t dx, uint32_t dy, uint32_t sx, uint32_t sy, uint32_t w, uint32_t h) {
    const uint32_t cpp = self->bpp / 8;
    return nv3_copy(dev_of(self), {dst, pitch_px * cpp, cpp}, dx, dy, {src, pitch_px * cpp, cpp}, sx, sy, w, h);
}
bool hw_clear_z16(FbDev* self, uint32_t off, uint32_t pitch_px, uint32_t w, uint32_t h, uint16_t z) {
    return nv3_clear_y16(dev_of(self), off, pitch_px * 2, 0, 0, w, h, z);
}
bool hw_fill_area(FbDev* self, const Area& a, uint32_t w, uint32_t h, uint32_t bytes, uint32_t pixel) {
    if (a.off > UINT32_MAX) return false;
    return nv3_fill(dev_of(self), {static_cast<uint32_t>(a.off), a.pitch, bytes}, a.x, a.y, w, h, pixel);
}
bool hw_copy_area(FbDev* self, const Area& dst, const Area& src, uint32_t w, uint32_t h, uint32_t bytes) {
    if (dst.off > UINT32_MAX || src.off > UINT32_MAX) return false;
    const Target2d td{static_cast<uint32_t>(dst.off), dst.pitch, bytes}, ts{static_cast<uint32_t>(src.off), src.pitch, bytes};
    const uint64_t d0 = dst.off + uint64_t{dst.y} * dst.pitch, d1 = dst.off + uint64_t{dst.y + h} * dst.pitch;
    const uint64_t s0 = src.off + uint64_t{src.y} * src.pitch, s1 = src.off + uint64_t{src.y + h} * src.pitch;
    if ((td.off != ts.off || td.pitch != ts.pitch) && d0 < s1 && s0 < d1) return false;
    return nv3_copy(dev_of(self), td, dst.x, dst.y, ts, src.x, src.y, w, h);
}
void nv3_flush(FbDev*) {} // PIO: every method is in the FIFO when written

} // namespace

// --- display ---

// rivafb CalcVClock with the NV03 limits: M 7 to 12 (8 to 13 at 14.318 MHz), P 0 to 3, VCO 128 to 256 MHz
uint32_t nv3_vpll(uint32_t khz, uint32_t crystal, uint32_t& pll) {
    const uint32_t low_m = crystal == 13500 ? 7 : 8, high_m = low_m + 5;
    uint32_t best = ~0u, out = 0;
    for (uint32_t p = 0; p <= 3; ++p) {
        const uint32_t vco = khz << p;
        if (vco < 128000 || vco > kMaxClock) continue;
        for (uint32_t m = low_m; m <= high_m; ++m)
            for (uint32_t n = vco * m / crystal; n <= vco * m / crystal + 1; ++n) {
                const uint32_t f = (crystal * n / m) >> p, delta = f > khz ? f - khz : khz - f;
                if (!n || n > 255 || crystal * n / m < 128000 || crystal * n / m > kMaxClock) continue;
                if (delta < best) best = delta, out = f, pll = p << 16 | n << 8 | m;
            }
    }
    return out;
}

// Burst (log2 of 16 byte units) and low water mark (8 bytes) of the CRTC FIFO; false keeps the defaults of rivafb
bool nv3_arbitration(uint32_t pclk, uint32_t mclk, uint32_t bpp, uint32_t& burst, uint32_t& lwm) {
    burst = 2, lwm = 0x24;
    if (!pclk || !mclk) return false;
    const ArbSim s{pclk, mclk};
    ArbFifo r;
    bool done = false;
    for (int p = 0; p < 2 && !done; ++p)
        for (int g = 128; g > 32 && !done; g >>= 1)
            for (int v = 128; v >= 32 && !done; v >>= 1) {
                ArbInfo a;
                a.gdrain = int64_t{pclk} * (bpp / 8), a.mdrain = 33000, a.priority = p, a.gburst = g, a.vburst = v;
                done = arb_run(r, s, a);
                if (done && g == 128 && r.glwm + g > 256) done = false;
            }
    if (!done) return false;
    burst = 0;
    for (int b = r.gburst >> 4; b >>= 1;) ++burst;
    lwm = static_cast<uint32_t>(r.glwm) >> 3;
    return true;
}

bool nv3_set_mode(FbDev* self, uint32_t width, uint32_t height, uint32_t depth) {
    RivaDev* d = dev_of(self);
    if (!(self->depths & depth_bit(depth))) return false;
    const uint32_t cpp = depth_bpp(depth) / 8, pitch_px = (width + 31u) & ~31u, pitch = pitch_px * cpp;
    const modes::EdidInfo& e = riva_edid();
    modes::ModeTiming m;
    if (!modes::mode_pick(e.valid ? &e : nullptr, width, height, kMaxClock, m) || m.flags & modes::kModeInterlace) return false;
    if (uint64_t{pitch} * height > vram_usable(d) || pitch / 8 > 0x7ff) return false;
    vga::Crtc c;
    if (!vga::crtc_from_mode(m, pitch / 8, c) || c.vtotal > 0x7ff || c.htotal > 0x1ff) return false;
    uint32_t pll = 0, burst = 0, lwm = 0;
    const uint32_t vclk = nv3_vpll(m.clock, d->crystal, pll);
    if (!vclk) return false;
    nv3_wait_idle(self);
    const bool arb = nv3_arbitration(vclk, pll_khz(rd(d, kPramdacMpll), d->crystal), cpp * 8, burst, lwm);
    auto b = [](uint32_t v, uint32_t bit, uint32_t to) { return static_cast<uint8_t>((v >> bit & 1u) << to); };
    const uint8_t screen = b(c.hblank_end, 6, 4) | b(c.vblank_start, 10, 3) | b(c.vsync_start, 10, 2) | b(c.vdisplay, 10, 1) | b(c.vtotal, 10, 0);
    const uint8_t horiz = b(c.htotal, 8, 0) | b(c.hdisplay, 8, 1) | b(c.hblank_start, 8, 2) | b(c.hsync_start, 8, 3);

    const vga::Io io = vga_of(d);
    unlock(d, io, true);
    io.seq_reset(true);
    io.misc(c.misc);
    static constexpr uint8_t kSeq[5] = {0x00, 0x01, 0x0f, 0x00, 0x0e};
    for (uint8_t i = 1; i < 5; ++i) io.sr(i, kSeq[i]);
    io.seq_reset(false);
    static constexpr uint8_t kGr[9] = {0, 0, 0, 0, 0, 0x40, 0x05, 0x0f, 0xff};
    for (uint8_t i = 0; i < 9; ++i) io.gr(i, kGr[i]);
    for (uint8_t i = 0; i < 16; ++i) io.attr(i, i);
    io.attr(0x10, 0x01), io.attr(0x11, 0x00), io.attr(0x12, 0x0f), io.attr(0x13, 0x00), io.attr(0x14, 0x00);
    io.attr_enable();
    io.unlock_crtc();
    for (uint8_t i = 0; i < 25; ++i)
        if (i != 0x11) io.cr(i, c.r[i]);
    io.cr(0x11, c.r[0x11]);
    io.cr(0x19, static_cast<uint8_t>((pitch / 8 & 0x700u) >> 3));
    io.cr(0x1a, width < 1280 ? 0x06 : 0x02);
    io.cr(0x25, screen);
    io.cr(0x28, static_cast<uint8_t>(cpp == 1 ? 1 : cpp == 2 ? 2 : 3));
    io.cr(0x2d, horiz);
    io.cr(0x1b, static_cast<uint8_t>(burst)), io.cr(0x20, static_cast<uint8_t>(lwm));
    io.cr(0x30, 0x00), io.cr(0x31, 0x78), io.cr(0x2f, 0x00), io.cr(0x39, 0xff); // cursor off
    // the CRTC scans with the width in 32 pixel units and the depth of PFB_CONFIG_0
    wr(d, kPfbConfig0, (pitch_px + 31u) / 32u | (cpp < 3 ? cpp : 3u) << 8 | 0x1000u);
    wr(d, kPramdacPllSel, 0x10010100);
    wr(d, kPramdacVpll, pll);
    wr(d, kPramdacGeneral, 0x00100100);
    wr(d, kGrIntr, kGrVblank);
    load_palette(io, depth);
    io.screen_off(false);

    d->scan_off = 0;
    self->width = width, self->height = height, self->pitch = pitch;
    self->set_depth(depth);
    self->fb_bytes = size_t{pitch} * height;
    if (d->ring)
        usr::KlogLine(*d->ring).s("[riva] mode ").u(width).s("x").u(height).s(" depth ").u(depth).s(", ").u(vclk).s(" kHz, FIFO burst ")
            .u(burst).s(" lwm ").u(lwm).s(arb ? "" : " (no valid setting, defaults)");
    return true;
}

// No PCRTC start register: CR0D, CR0C, CR19[4:0] and CR2D[6:5] hold the start in words
bool nv3_set_scanout(FbDev* self, uint32_t vram_off, bool vsync) {
    RivaDev* d = dev_of(self);
    if ((vram_off & 3u) || uint64_t{vram_off} + self->fb_bytes > vram_usable(d)) return false;
    const vga::Io io = vga_of(d);
    const uint32_t w = vram_off >> 2;
    unlock(d, io, true);
    io.cr(0x0d, static_cast<uint8_t>(w)), io.cr(0x0c, static_cast<uint8_t>(w >> 8));
    io.cr(0x19, static_cast<uint8_t>((io.cr(0x19) & ~0x1fu) | (w >> 16 & 0x1fu)));
    io.cr(0x2d, static_cast<uint8_t>((io.cr(0x2d) & ~0x60u) | (w >> 16 & 0x60u)));
    d->scan_off = vram_off;
    if (vsync && d->ring) io.wait_vretrace();
    return true;
}

// 15 bit, where front, back and depth buffer fit: the one depth of the 3D engine
bool nv3_display_init(RivaDev* d) {
    read_edid(d);
    const modes::EdidInfo& e = riva_edid();
    modes::ModeTiming pref;
    uint32_t sizes[4][2] = {{1024, 768}, {1024, 768}, {800, 600}, {640, 480}};
    if (e.valid && modes::mode_preferred(e, kMaxClock, pref)) sizes[0][0] = pref.hdisplay, sizes[0][1] = pref.vdisplay;
    for (const auto& s : sizes)
        if (uint64_t{(s[0] + 31u) & ~31u} * s[1] * 2 * 3 <= vram_usable(d) && nv3_set_mode(&d->base, s[0], s[1], 15)) return true;
    return nv3_set_mode(&d->base, 640, 480, 15) || nv3_set_mode(&d->base, 640, 480, 8);
}

// --- card ---

// rivafb nv3GetConfig: SDRAM (PFB_BOOT_0 bit 5) on a 128ZX (revision 0x2x, x >= 2) or SGRAM
uint32_t nv3_vram_bytes(uint32_t pfb, uint32_t boot0) {
    uint32_t mb;
    if (pfb & 0x20u) mb = ((boot0 & 0xf0u) == 0x20u && (boot0 & 0x0fu) >= 2) ? ((pfb & 3u) == 2 ? 4 : (pfb & 3u) == 1 ? 2 : 8) : 8;
    else mb = (pfb & 3u) == 0 ? 8 : (pfb & 3u) == 2 ? 4 : 2;
    return mb << 20;
}

// Engine, channel and hooks of a card whose memory and apertures are known
void nv3_init_card(RivaDev* d) {
    wr(d, kPmcIntrEn, 0);
    wr(d, kPmcEnable, 0xffff00ffu), wr(d, kPmcEnable, 0xffffffffu);
    wr(d, kPtimerNum, 8), wr(d, kPtimerDen, 3), wr(d, kPtimerIntrEn, 0), wr(d, kPtimerIntr, ~0u);
    wr(d, kFifoCaches, 0), wr(d, kCache1Push0, 0), wr(d, kCache1Pull0, 0);
    if (!make_objects(d)) {
        if (d->ring) usr::KlogLine(*d->ring).s("[riva] NV03: no room for the objects in instance memory");
        d->dead = true;
    }
    start_graph(d);
    start_fifo(d);
    for (uint32_t i = 0; i < 8; ++i) d->base.pixels[(d->scratch_off >> 2) + i] = ~0u; // the white 4x4 texture
    start_channel(d);

    d->base.vram_bytes = vram_usable(d);
    d->base.hw_present = d->base.hw_2d_accel = true;
    d->base.hw_3d_accel = !d->dead;
    d->base.hw_status = riva_hw_status;
    d->base.hw_flush = nv3_flush, d->base.hw_wait_idle = nv3_wait_idle;
    d->base.hw_set_mode = nv3_set_mode, d->base.hw_set_scanout = nv3_set_scanout;
    d->base.scanout_align = 32;
    d->base.depths = kDepth8 | kDepth15 | kDepth32; // RGB555 only, no 565
    d->base.hw_fill_rect = hw_fill_rect, d->base.hw_blit_2d = hw_blit_2d, d->base.hw_clear_z16 = hw_clear_z16;
    d->base.hw_fill_area = hw_fill_area, d->base.hw_copy_area = hw_copy_area;
    nv3_init_pipe(d->base);
    nv3_wait_idle(&d->base);
}

FbDev* probe_nv3(abi::IoRing& ring, const abi::PciDevInfo& p, uintptr_t regs, uintptr_t fb_va, uint32_t boot0) {
    if (p.bar[1].map_size < kPraminBar1 + kPraminBytes) return nullptr; // instance memory window
    RivaDev& d = g_riva;
    d = RivaDev{}, g_nv3 = Nv3{};
    d.ring = &ring, d.regs = regs, d.chipset = 0x03, d.base.name = "nv-riva", d.has_3d = true;
    d.vram = nv3_vram_bytes(r32(regs, kPfbBoot0), boot0);
    d.crystal = r32(regs, kPextdevBoot0) & 0x40u ? 14318 : 13500;
    d.scratch_off = d.vram - kRaminReserve - kTexAlign, d.cursor_off = d.scratch_off;
    g_nv3.pramin = fb_va + kPraminBar1;
    usr::KlogLine(ring).s("[riva] NV03 (").x(p.vendor, 4).s(":").x(p.device, 4).s(" rev ").x(boot0 & 0xffu, 2).s("), ").u(d.vram >> 20).s(" MB, crystal ")
        .u(d.crystal).s(" kHz");
    d.base.pixels = reinterpret_cast<volatile uint32_t*>(fb_va);
    nv3_init_card(&d);
    if (!nv3_display_init(&d)) return nullptr;
    return &d.base;
}

} // namespace fb::riva::nv3
