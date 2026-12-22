// HP VISUALIZE-FX5/FX10 (PCI 103c:1008): probe, card memory, flow control, command stream, lockups, engine init
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/hp-visfx/visfx.h"

#include "common/klog.h"
#include "common/pci_client.h"

namespace fb::visfx {

VisfxDev g_visfx;

constexpr uint64_t kRehashUs = 100000;
constexpr uint64_t kTimeoutUs = 500000; // the ROM's idle and flow control waits
constexpr uint32_t kSpinPolls = 2000;
constexpr uint64_t kHostPolls = 1u << 20; // without a clock (host test): polls before a lockup

uint64_t now_us(VisfxDev* d) { return d->ring ? usr::clock_us(*d->ring) : d->clock++; }
void sleep_ms(VisfxDev* d, uint32_t ms) {
    if (d->ring) usr::sleep_ms(*d->ring, ms);
    else d->clock += uint64_t{ms} * 1000;
}

void lost(VisfxDev* d, const char* what) {
    if (d->dead) return;
    ++d->lockups;
    d->dead = d->base.hw_lost = true;
    if (d->ring) usr::KlogLine(*d->ring).s("[visfx] ").s(what).s(", status ").x(rd(d, kStatus)).s(": drawing disabled");
}

// Polls until done() or the timeout; false: a lockup
template <typename F> static bool poll(VisfxDev* d, F done) {
    const uint64_t start = now_us(d);
    for (uint64_t polls = 0;; ++polls) {
        if (done()) return true;
        if (polls < kSpinPolls) continue;
        if (!d->ring) {
            if (polls > kHostPolls) return false;
            continue;
        }
        if (now_us(d) - start > kTimeoutUs) return false;
    }
}

// As the ROM's flow_ctrl: 32-bit stores take 2 entries per word, doublewords 4 and stay above the cycle stretch margin
bool reserve(VisfxDev* d, uint32_t words) {
    if (d->dead) return false;
    const bool wide = wide_stores();
    const uint32_t cost = wide ? 4 * ((words + 1) / 2) : 2 * words;
    const uint32_t need = cost + kFifoSlack + (wide ? kFifoStretch : 0);
    const uint32_t refill = wide && need < kFifoLowWater + cost ? kFifoLowWater + cost : need;
    if (d->fifo_free < need) {
        uint32_t free = 0;
        if (!poll(d, [&] { return (free = rd(d, kFifoFree)) >= refill; })) {
            lost(d, "FIFO full");
            return false;
        }
        d->fifo_free = free;
    }
    d->fifo_free -= cost;
    return true;
}

void wr(VisfxDev* d, uint32_t reg, uint32_t v) {
    if (reserve(d, 1)) w32(d->regs, reg, v);
}

// The ROM mirrors every store to the system region at 0x6415e0
void wr_sys(VisfxDev* d, uint32_t reg, uint32_t v) {
    w32(d->regs, reg, v);
    w32(d->regs, 0x6415e0, v);
}

// Region 0 flash: byte loads only, as the ROM reads it
uint32_t flash_rd(const VisfxDev* d, uint32_t off) {
    uint32_t v = 0;
    for (uint32_t i = 0; i < 4; ++i) v = v << 8 | r8(d->regs, off + i);
    return v;
}

bool wait_idle(VisfxDev* d) {
    if (d->dead) return false;
    uint32_t st = 0;
    if (!poll(d, [&] { return !((st = rd(d, kStatus)) & kStatusBusy) || (st & kStatusFault); })) {
        lost(d, "engine busy");
        return false;
    }
    if (st & kStatusFault) {
        lost(d, "engine fault");
        return false;
    }
    return true;
}

// --- the command stream through the FIFO window (Mesa's path for 3D, fills, copies and texel uploads) ---

namespace {

// One word; with 64-bit stores the window pointer advances when a pair completes
void window_put(VisfxDev* d, uint32_t v) {
    if (!wide_stores()) {
        w32(d->regs, kFifoWindow + d->fifo_ptr, v);
        d->fifo_ptr += 4;
        return;
    }
    if (!d->half_valid) {
        d->half = v, d->half_valid = true;
        return;
    }
    w64(d->regs, kFifoWindow + d->fifo_ptr, d->half, v);
    d->half_valid = false;
    d->fifo_ptr += 8;
}

void window_commit(VisfxDev* d) {
    if (d->half_valid) window_put(d, 0);
    w32(d->regs, kFifoCommit, kFifoCommitAll);
    d->fifo_ptr = 0;
    ++d->commits;
}

} // namespace

void put_n(VisfxDev* d, uint32_t reg, const uint32_t* v, uint32_t n) {
    gpu::Vec<uint32_t>& s = d->cmd;
    while (n) {
        const uint32_t k = n < kPktMax ? n : kPktMax;
        s.push(pkt(k, reg));
        for (uint32_t i = 0; i < k; ++i) s.push(v[i]);
        v += k, n -= k, reg += 4 * k;
    }
}
void put(VisfxDev* d, uint32_t reg, uint32_t v) { put_n(d, reg, &v, 1); }
// n words to one register
void put_rep(VisfxDev* d, uint32_t reg, const uint32_t* v, uint32_t n) {
    gpu::Vec<uint32_t>& s = d->cmd;
    while (n) {
        const uint32_t k = n < kPktMax ? n : kPktMax;
        s.push(pkt(k, reg) | kPktRepeat);
        for (uint32_t i = 0; i < k; ++i) s.push(v[i]);
        v += k, n -= k;
    }
}

// The queued packets to the window, as the Linux driver's submit: a reservation per packet, no two packets in one
// doubleword, the window committed at its end and after the batch
void commit(VisfxDev* d) {
    gpu::Vec<uint32_t>& s = d->cmd;
    if (!s.size()) return;
    for (size_t i = 0; i < s.size() && !d->dead;) {
        const uint32_t n = 1 + (s[i] >> 27);
        if (!reserve(d, n + 1)) break;
        if (d->fifo_ptr >= kFifoWindowSize) window_commit(d);
        if (wide_stores() && (n & 1)) window_put(d, 0);
        for (uint32_t j = 0; j < n; ++j) window_put(d, s[i + j]);
        i += n, ++d->packets;
    }
    s.clear();
    if (d->dead) return;
    window_commit(d);
    d->stream_pending = true;
}

// glFinish order: commit, then idle; direct stores and loads are ordered after the stream only then (open)
bool drain(VisfxDev* d) {
    commit(d);
    d->stream_pending = false;
    return wait_idle(d);
}

// --- card memory and the X server's static buffers ---

// fbmComputeSurfaceSize / fbmComputeBmap: n = pitch in tiles of 64 bytes x 32 rows
bool surface_layout(SurfType type, uint32_t cpp, uint32_t w, uint32_t h, Layout& l) {
    constexpr uint8_t kTypeFmt[8] = {0, 0, 1, 4, 5, 6, 5, 0};
    if (!w || !h || w > 0x8000 || h > 0x8000 || (cpp != 1 && cpp != 2 && cpp != 4)) return false;
    const uint32_t t = static_cast<uint32_t>(type), down = (h + kTileH - 1) / kTileH;
    l.align = 0x1000;
    switch (type) {
    case SurfType::kImage:
    case SurfType::kDepth: l.n = 4 * ((w + 255) / 256) * cpp, l.align = 0x4000; break;
    case SurfType::kAttr: l.n = (((w + 1) / 2 + 63) / 64 + 7) & ~7u; break;
    case SurfType::kTexture: l.n = (w * cpp + kTileW - 1) / kTileW; break;
    }
    if (l.n > 0xfff || uint64_t{kTileBytes} * l.n * down > kCardMemMax) return false;
    l.size = (uint64_t{kTileBytes} * l.n * down + 0xfff) & ~uint64_t{0xfff};
    if (type == SurfType::kDepth) l.size = (l.size + 0x3fff) & ~uint64_t{0x3fff};
    if (type == SurfType::kTexture) {
        if (l.size > 0x800) l.size = (l.size + 0x3fff) & ~uint64_t{0x3fff};
        l.align = l.size > 0x4000 ? 0x4000 : 0x1000;
    }
    l.fmt = kTypeFmt[t], l.kind = type == SurfType::kAttr ? 0 : cpp == 4 ? 2 : cpp - 1;
    return true;
}

bool make_surface(SurfType type, uint32_t cpp, uint32_t w, uint32_t h, uint64_t off, Surface& s) {
    Layout l;
    if (!surface_layout(type, cpp, w, h, l) || (off & (l.align - 1)) || off + l.size > kCardMemMax) return false;
    s.off = off, s.bmap = bmap(off, l), s.w = w, s.h = h, s.cpp = cpp, s.size = l.size;
    s.fmt = type == SurfType::kDepth ? kFmtZ : kFmtImage;
    return true;
}

namespace {

constexpr struct {
    SurfType type;
    uint8_t cpp;
} kStaticBuf[kStatics] = {{SurfType::kAttr, 1}, {SurfType::kImage, 4}, {SurfType::kDepth, 4}, {SurfType::kImage, 1}, {SurfType::kImage, 4}};

// fbmSetupStaticBuffers: stacked down from the end of card memory, sized for the largest timing; false: no room
bool static_buffers(VisfxDev* d) {
    uint64_t top = d->card_mem;
    for (uint32_t i = 0; i < kStatics; ++i) {
        Layout l;
        if (!surface_layout(kStaticBuf[i].type, kStaticBuf[i].cpp, d->max_w, d->max_h, l) || top < l.size + 0x2000) return false;
        const uint64_t base = (top - l.size) & ~uint64_t{l.align - 1};
        Surface& s = d->statics[i];
        s.off = base, s.bmap = bmap(base, l), s.w = d->max_w, s.h = d->max_h, s.cpp = kStaticBuf[i].cpp, s.size = l.size;
        s.fmt = i == kStaticOverlay ? kFmtOverlay : kStaticBuf[i].type == SurfType::kDepth ? kFmtZ : kFmtImage;
        top = base;
    }
    return true;
}

} // namespace

// Memory size, the static buffers for the largest timing that fits, offscreen memory below them
bool card_setup(VisfxDev* d) {
    d->card_mem = uint64_t{rd(d, kMemConfig) & 0x1f} << 25;
    if (d->card_mem > kCardMemMax) d->card_mem = kCardMemMax;
    if (!d->card_mem) return false;
    timings_init(d);
    // the largest timings go when their buffers do not fit
    for (;;) {
        d->max_w = d->max_h = 0;
        for (const Timing& t : d->timings) {
            if (t.w > d->max_w) d->max_w = t.w;
            if (t.h > d->max_h) d->max_h = t.h;
        }
        if (!d->timings.size()) return false;
        if (static_buffers(d)) break;
        uint32_t big = 0;
        for (uint32_t i = 1; i < d->timings.size(); ++i)
            if (uint64_t{d->timings[i].w} * d->timings[i].h > uint64_t{d->timings[big].w} * d->timings[big].h) big = i;
        for (uint32_t i = big; i + 1 < d->timings.size(); ++i) d->timings[i] = d->timings[i + 1];
        d->timings.pop();
    }
    d->base.vram_bytes = static_cast<size_t>(d->statics[kStatics - 1].off);
    return true;
}

// --- engine init: LegoScreen::setupHardware as the Linux driver runs it ---

// STI sti_util op 3: idle, bracket with 0x24b00c / 0xac1020 unless the timing generator is latched
bool sti_reg_write(VisfxDev* d, uint32_t reg, uint32_t v) {
    if (!wait_idle(d)) return false;
    const bool bracket = !(rd(d, kVideoState) & kVideoLatch);
    if (bracket) w32(d->regs, kVideoWriteEn, kVideoLatch), w32(d->regs, kAttrUpdate, 1);
    w32(d->regs, reg, v);
    if (bracket) w32(d->regs, kVideoWriteEn, 0);
    return true;
}

namespace {

void set_clip(VisfxDev* d, uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1) {
    if (!reserve(d, 2)) return;
    w64(d->regs, kClipMin, xy(x0, y0), xy(x1, y1));
}

// Direct fill as legoSolid_PolyFillRect (init only: before the stream starts)
void fill_direct(VisfxDev* d, const Surface& s, uint32_t w, uint32_t h, uint32_t pixel, uint32_t pmask) {
    if (!reserve(d, 12)) return;
    w32(d->regs, kOpMark, kOpBegin), w32(d->regs, kPmask, pmask), w32(d->regs, kFg, pixel);
    w32(d->regs, kReg9211e8, 0), w32(d->regs, kDstBmap, s.bmap), w32(d->regs, kCmd, kCmdSolid);
    w32(d->regs, kEngineCtrl, 0), w32(d->regs, kPixOffset, 0);
    set_clip(d, 0, 0, w, h);
    if (!reserve(d, 4)) return;
    w32(d->regs, kClipRec, 0), w32(d->regs, kRectDst, xy(0, 0)), w32(d->regs, kRectFill, xy(w, h)), w32(d->regs, kOpMark, 0);
}

// legoClipPlanePaint: bit 7 of every clip plane pixel gates 2D writes (1: writable); boxes of up to 0x5f rows
void clip_planes_paint(VisfxDev* d) {
    const Surface& cp = d->statics[kStaticClip];
    set_clip(d, 0, 0, d->max_w, d->max_h);
    if (!reserve(d, 7)) return;
    w32(d->regs, kPixOffset, 0), w32(d->regs, kClipRec, 0), w32(d->regs, kEngineCtrl, 0);
    w32(d->regs, kPmask, cp.bmap & 3 ? kClipBit : kClipBit * 0x01010101u), w32(d->regs, kFg, kClipBit);
    w32(d->regs, kReg9211e8, 0), w32(d->regs, kDstBmap, cp.bmap);
    wr(d, kCmd, kCmdClipPaint);
    for (uint32_t y = 0, h; y < d->max_h; y += h) {
        h = d->max_h - y < kRectBoxRows ? d->max_h - y : kRectBoxRows;
        if (!reserve(d, 2)) return;
        w32(d->regs, kRectBox, xy(0, y)), w32(d->regs, kRectBox + 4, xy(d->max_w, h));
    }
}

void load_lut(VisfxDev* d) {
    for (uint32_t i = 0; i < 256; ++i) {
        if (!reserve(d, 2)) return;
        w32(d->regs, kLutCtrl, kLutWrite | i), w32(d->regs, kLutData, i << 16 | i << 8 | i);
    }
}

// legoInitializeAttributes: attribute index 0 = 24-bit image on LUT 0 showing buffer A, the overlay transparent
bool init_attributes(VisfxDev* d) {
    for (uint32_t i = 0; i < kAttrEntries; ++i) {
        if (!reserve(d, 3)) return false;
        w32(d->regs, kAttrExtra + 4 * i, 0), w32(d->regs, kAttrTable + 4 * i, 0), w32(d->regs, kAttrDbuf + 4 * i, 0);
    }
    if (!sti_reg_write(d, 0x800260, 0x02000000) || !reserve(d, 5)) return false;
    w32(d->regs, 0x800264, 2), w32(d->regs, 0x80026c, 0), w32(d->regs, kAttrTable, kAttrImage24Lut0);
    w32(d->regs, kAttrDbuf, 0), w32(d->regs, kAttrExtra, 0);
    fill_direct(d, d->statics[kStaticAttr], d->max_w, d->max_h, 0, ~0u);
    if (!reserve(d, 3)) return false;
    w32(d->regs, 0x800264, 0x00010002), w32(d->regs, 0x800248, 0), w32(d->regs, 0x80024c, 0);
    load_lut(d);
    // legoOverlayInit: overlay colour key white over every overlay pixel, attribute nibbles 0
    if (!reserve(d, 3)) return false;
    w32(d->regs, 0x800248, 0x00ffffff), w32(d->regs, 0x80024c, 0x00ffffff), w32(d->regs, 0x800264, 0x00010002);
    fill_direct(d, d->statics[kStaticOverlay], d->max_w, d->max_h, 0xffffffffu, ~0u);
    fill_direct(d, d->statics[kStaticAttr], d->max_w, d->max_h, 0, 0x88888888u);
    d->shown = 0;
    return true;
}

} // namespace

bool hw_init(VisfxDev* d) {
    if (!wait_idle(d)) return false;
    // legoInitMiscHardware: the video buffer registers of the X layout
    if (!sti_reg_write(d, kVideoAttr, d->statics[kStaticAttr].bmap) || !sti_reg_write(d, kVideoScreen, d->statics[kStaticImage].bmap))
        return false;
    wr(d, kClipBmap, d->statics[kStaticClip].bmap);
    if (!sti_reg_write(d, kVideoOverlay, d->statics[kStaticOverlay].bmap) || !sti_reg_write(d, kVideoScreenB, d->statics[kStaticImageB].bmap) ||
        !sti_reg_write(d, 0x800240, 0x81030002) || !sti_reg_write(d, 0x800268, 0))
        return false;
    wr(d, kPlaneMask, 0xff), wr(d, kVideoCtrl, kVideoOn);
    if (!reserve(d, 19)) return false;
    w32(d->regs, kDma600, 0), w32(d->regs, kByteLaneR, kLaneDefault), w32(d->regs, kByteLaneW, kLaneDefault);
    w32(d->regs, 0xb08044, kLaneDefault), w32(d->regs, 0xb08048, kLaneDefault), w32(d->regs, 0xb08008, 0x35), w32(d->regs, 0xb0800c, 0x99);
    w32(d->regs, kFragSrc, 0), w32(d->regs, kRastEnable2d, 1), w32(d->regs, kRop, 0), w32(d->regs, 0xb08004, 0);
    w64(d->regs, kClipMin, xy(0, 0), xy(d->width, d->height));
    w32(d->regs, kPixOffset, 0), w32(d->regs, kClipRec, 0), w32(d->regs, kOpMark, 0), w32(d->regs, 0x921120, 0x00080000);
    w32(d->regs, kTexCtrl2d, 0), w32(d->regs, kFcMode, 0), w32(d->regs, kClipBmap, d->statics[kStaticClip].bmap), w32(d->regs, 0x9211cc, 0);
    clip_planes_paint(d);
    if (!init_attributes(d)) return false;
    return wait_idle(d);
}

namespace {

void num(gpu::Vec<char>& out, const char* key, uint64_t v) {
    char s[24];
    int n = 0;
    do s[n++] = static_cast<char>('0' + v % 10), v /= 10;
    while (v);
    out.append(" ", 1), out.append(key, __builtin_strlen(key)), out.append("=", 1);
    while (n) out.append(&s[--n], 1);
}

void hw_status(FbDev* self, gpu::Vec<char>& out) {
    const VisfxDev* d = dev_of(self);
    num(out, "card_mb", d->card_mem >> 20), num(out, "max_w", d->max_w), num(out, "max_h", d->max_h), num(out, "timings", d->timings.size());
    num(out, "triangles", d->triangles), num(out, "draws", d->draws), num(out, "fills", d->fills), num(out, "copies", d->copies);
    num(out, "uploads", d->uploads), num(out, "upload_kb", d->up_bytes >> 10), num(out, "downloads", d->downloads);
    num(out, "download_kb", d->down_bytes >> 10), num(out, "dma_blocks", d->dma_blocks), num(out, "mirrors", d->mirrors.size());
    num(out, "hashes", d->hashes), num(out, "packets", d->packets), num(out, "commits", d->commits), num(out, "flips", d->flips);
    num(out, "lockups", d->lockups);
}

void visfx_wait_idle_hook(FbDev* self) {
    VisfxDev* d = dev_of(self);
    if (d->dead) return;
    sync_all(d);
    ++d->epoch;
}

// After every batch: the screen on the card shows what the host drew
void visfx_flush(FbDev* self) {
    VisfxDev* d = dev_of(self);
    if (d->dead) return;
    const int s = holder(d, d->shown);
    if (s != kNoSlot) mirror_prepare(d, d->mirrors[s], 0, d->mirrors[s].h);
    commit(d);
}

void visfx_vram_free(FbDev* self, uint64_t off, uint64_t bytes) { mirrors_free(dev_of(self), off, bytes); }

// The display is refreshed from the host copy between requests, for CPU drawing without a flush
// Writers of the mapped screen call no hook: its bands are hashed again at most every kRehashUs
void visfx_poll(FbDev* self, uint64_t now) {
    VisfxDev* d = dev_of(self);
    if (now - d->rehash_us >= kRehashUs) ++d->epoch, d->rehash_us = now;
    visfx_flush(self);
}

} // namespace

void visfx_hooks(VisfxDev* d) {
    FbDev& b = d->base;
    b.name = "hp-visfx";
    b.hw_info = "HP VISUALIZE-FX";
    b.hw_present = b.hw_2d_accel = b.hw_3d_accel = b.hw_stencil = true;
    b.hw_status = hw_status;
    b.hw_wait_idle = visfx_wait_idle_hook, b.hw_flush = visfx_flush, b.hw_poll_display = visfx_poll;
    b.hw_vram_free = visfx_vram_free;
    b.hw_set_mode = visfx_hw_set_mode, b.hw_set_scanout = visfx_hw_set_scanout;
    b.depths = kDepth32;
    init_2d(b);
    init_pipe(b);
}

void visfx_reset(VisfxDev* d) {
    while (d->mirrors.size()) mirror_drop(d, static_cast<uint32_t>(d->mirrors.size() - 1));
    d->timings.clear(), d->cmd.clear();
    d->half_valid = false;
    d->base = FbDev{};
    d->ring = nullptr, d->regs = 0, d->card_mem = 0, d->max_w = d->max_h = 0;
    for (Surface& s : d->statics) s = Surface{};
    d->dead = d->stream_pending = false, d->fifo_free = d->fifo_ptr = 0;
    d->epoch = 1, d->rehash_us = 0, d->clock = 0, d->shown = 0, d->zs_painted.clear();
    d->cur_timing = -1, d->width = d->height = d->cfg_outputs = 0, d->have_edid = d->cursor_on = false;
    d->cur_hot_x = d->cur_hot_y = 0, d->dma = DmaBuf{}, d->dma_on = d->dma_failed = false;
    d->edid.modes.clear(), d->edid.raw.clear(), d->edid.valid = d->edid.has_range = false;
    d->gl_ready = d->in_3d = d->tex_used = d->zbind_moved = false, d->tex_env = 0;
    d->fills = d->copies = d->uploads = d->downloads = d->up_bytes = d->down_bytes = d->triangles = d->draws = 0;
    d->flips = d->lockups = d->packets = d->commits = d->hashes = d->dma_blocks = 0;
}

} // namespace fb::visfx

namespace fb {
using namespace visfx;

FbDev* probe_hp_visfx_pci(abi::IoRing& ring, const abi::PciDevInfo& p) {
    const uintptr_t regs = abi::pci_bar_va(p, 0);
    if (!regs || p.bar[0].map_size < kRegsSize) return nullptr;
    VisfxDev& d = g_visfx;
    visfx_reset(&d);
    d.ring = &ring, d.regs = regs;
    if (!card_setup(&d)) {
        usr::KlogLine(ring).s("[visfx] card memory 0x").x(rd(&d, kMemConfig)).s(": no room for the static buffers");
        return nullptr;
    }
    // the host copy of linear surfaces: offsets are card offsets, pages come on first use
    uint64_t va = 0;
    abi::Sqe mp = usr::make_sqe(abi::OpCode::kMap, 0, 0, static_cast<uint32_t>(d.base.vram_bytes), abi::kProtRead | abi::kProtWrite | abi::kMapLazy, 0);
    mp.aux[0] = reinterpret_cast<uintptr_t>(&va);
    if (usr::ring_call(ring, mp) != 0 || !va) return nullptr;
    visfx_hooks(&d);
    d.base.pixels = reinterpret_cast<volatile uint32_t*>(va);
    usr::KlogLine(ring).s("[visfx] VISUALIZE-FX rev ").x(p.rev, 2).s(", ").u(static_cast<uint32_t>(d.card_mem >> 20)).s(" MiB, buffers for ")
        .u(d.max_w).s("x").u(d.max_h).s(", ").u(d.timings.size()).s(" timings");
    if (!display_init(&d)) return nullptr;
    dma_init(&d);
    return &d.base;
}

} // namespace fb
