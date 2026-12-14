// NVIDIA Tesla 2D acceleration (class 0x502d): solid fills and screen-to-screen copies through the GPFIFO channel
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Methods per Mesa nv50_2d.xml.h; setup follows Mesa nv50_screen_init_hwctx(), fill/copy follow
// xf86-video-nouveau nv50_exa.c (DRAW_SHAPE rectangles, BLIT with unit scale).

#include "nvt.h"

namespace fb::nvt {
namespace {

constexpr uint32_t k2d = 4; // Mesa SUBC_2D
constexpr uint32_t kMaxDim = 8192;
constexpr uint32_t kFmtBgra8 = 0xcf; // G80_SURFACE_FORMAT_BGRA8_UNORM

// 502d methods
constexpr uint32_t kObject = 0x0000, kSerialize = 0x0110, kDmaNotify = 0x0180, kDstFormat = 0x0200;
constexpr uint32_t kSrcFormat = 0x0230, kCondMode = 0x026c; // PITCH at FORMAT + 0x14
constexpr uint32_t kClipEnable = 0x0290, kColorKeyEnable = 0x029c, kOperation = 0x02ac, kDrawShape = 0x0580;
constexpr uint32_t kDrawPoint32 = 0x0600, kSafeOverlap = 0x0888, kBlitControl = 0x088c, kBlitDstX = 0x08b0;
constexpr uint32_t kCondAlways = 1, kOpSrcCopy = 3, kShapeRects = 4;

uint32_t hi(uint64_t v) { return static_cast<uint32_t>(v >> 32); }
uint32_t lo(uint64_t v) { return static_cast<uint32_t>(v); }

bool to_vram(const Device& d, uint32_t off, uint64_t bytes, uint64_t& vram) {
    vram = d.scanout_vram + off;
    return bytes && uint64_t{off} + bytes <= d.base.vram_bytes;
}

// Rect inside a pitch_px x kMaxDim surface, computed without 32-bit wrap.
bool rect_ok(uint32_t pitch_px, uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    return pitch_px && pitch_px <= kMaxDim && w && h && uint64_t{x} + w <= pitch_px && uint64_t{y} + h <= kMaxDim;
}

// Linear A8R8G8B8 surface (NV50EXAAcquireSurface2D, untiled): FORMAT, LINEAR, PITCH, WIDTH, HEIGHT, ADDRESS.
void surface(Pb& pb, uint32_t mthd, uint64_t vram, uint32_t pitch_px, uint32_t rows) {
    const uint64_t va = kVmBase + vram;
    pb.mthd(k2d, mthd, kFmtBgra8, 1);
    pb.mthd(k2d, mthd + 0x14, pitch_px * 4, pitch_px, rows, hi(va), lo(va));
}

bool hw_fill_rect(FbDev* self, uint32_t dst, uint32_t pitch_px, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                  uint32_t rgb) {
    Device& d = dev(self);
    uint64_t vram;
    if (!rect_ok(pitch_px, x, y, w, h) || !to_vram(d, dst, uint64_t{y + h} * pitch_px * 4, vram)) return false;
    Pb pb(d, 24);
    if (!pb.ok()) return false;
    surface(pb, kDstFormat, vram, pitch_px, y + h);
    pb.mthd(k2d, kDrawShape, kShapeRects, kFmtBgra8, rgb);
    pb.mthd(k2d, kDrawPoint32, x, y, x + w, y + h);
    return true;
}

void blit_once(Pb& pb, uint64_t dst, uint64_t src, uint32_t rows, uint32_t pitch_px, uint32_t dx, uint32_t dy,
               uint32_t sx, uint32_t sy, uint32_t w, uint32_t h) {
    surface(pb, kDstFormat, dst, pitch_px, rows);
    surface(pb, kSrcFormat, src, pitch_px, rows);
    pb.mthd(k2d, kSerialize, 0);
    pb.mthd(k2d, kBlitControl, 0);
    pb.mthd(k2d, kBlitDstX, dx, dy, w, h, 0, 1, 0, 1, 0, sx, 0, sy);
}

// Overlapping copies inside one surface are split into non-overlapping bands with a serialize in between.
bool hw_blit_2d(FbDev* self, uint32_t dst, uint32_t src, uint32_t pitch_px, uint32_t dx, uint32_t dy, uint32_t sx,
                uint32_t sy, uint32_t w, uint32_t h) {
    Device& d = dev(self);
    if (!rect_ok(pitch_px, dx, dy, w, h) || !rect_ok(pitch_px, sx, sy, w, h)) return false;
    const uint32_t rows = (dy > sy ? dy : sy) + h;
    uint64_t dv, sv;
    const uint64_t bytes = uint64_t{rows} * pitch_px * 4;
    if (!to_vram(d, dst, bytes, dv) || !to_vram(d, src, bytes, sv)) return false;
    const bool overlap = dv == sv && dx < sx + w && sx < dx + w && dy < sy + h && sy < dy + h && (dx != sx || dy != sy);
    constexpr uint32_t kWords = 35; // 2 surfaces (9), serialize, control, BLIT_DST_X..SRC_Y (13)
    if (!overlap) {
        Pb pb(d, kWords);
        if (!pb.ok()) return false;
        blit_once(pb, dv, sv, rows, pitch_px, dx, dy, sx, sy, w, h);
        return true;
    }
    const bool vertical = dy != sy;
    const uint32_t len = vertical ? h : w;
    const uint32_t band = vertical ? (dy > sy ? dy - sy : sy - dy) : (dx > sx ? dx - sx : sx - dx);
    const bool backwards = vertical ? dy > sy : dx > sx;
    for (uint32_t done = 0; done < len; done += band) {
        const uint32_t n = len - done < band ? len - done : band;
        const uint32_t off = backwards ? len - done - n : done;
        Pb pb(d, kWords + 2);
        if (!pb.ok()) return false;
        if (vertical) blit_once(pb, dv, sv, rows, pitch_px, dx, dy + off, sx, sy + off, w, n);
        else blit_once(pb, dv, sv, rows, pitch_px, dx + off, dy, sx + off, sy, n, h);
        pb.mthd(k2d, kSerialize, 0);
    }
    return true;
}

void hw_wait_idle(FbDev* self) {
    Device& d = dev(self);
    if (fence_wait(d, fence_emit(d))) (void)d.mmio.wait(2000 * kMsec, [&] { return gr_idle(d); });
}

} // namespace

// Object binding and 2D defaults (Mesa nv50_screen_init_hwctx), then a fence round trip through PGRAPH.
bool accel_init(Device& d) {
    {
        Pb pb(d, 24);
        if (!pb.ok()) return d.fail("accel: push buffer");
        pb.mthd(k2d, kObject, kHandle2d);
        pb.mthd(k2d, kDmaNotify, kHandleVm, kHandleVm, kHandleVm, kHandleVm); // NOTIFY, DST, SRC, COND
        pb.mthd(k2d, kOperation, kOpSrcCopy);
        pb.mthd(k2d, kClipEnable, 0);
        pb.mthd(k2d, kColorKeyEnable, 0);
        pb.mthd(k2d, kSafeOverlap, 1);
        pb.mthd(k2d, kCondMode, kCondAlways);
    }
    if (!fence_wait(d, fence_emit(d))) return false;
    if (!d.mmio.wait(2000 * kMsec, [&] { return gr_idle(d); })) return d.fail("accel: pgraph stays busy");
    const char* before = d.status;
    gr_poll_errors(d);
    fifo_poll_errors(d);
    return d.status == before;
}

void accel_hook(Device& d) {
    FbDev& b = d.base;
    b.hw_2d_accel = true;
    b.hw_fill_rect = hw_fill_rect;
    b.hw_blit_2d = hw_blit_2d;
    b.hw_wait_idle = hw_wait_idle;
}

} // namespace fb::nvt
