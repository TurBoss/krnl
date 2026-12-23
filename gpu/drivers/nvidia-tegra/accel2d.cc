// NVIDIA Tegra20/30 2D engine behind the FbDev fill and copy hooks
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/nvidia-tegra/accel2d.h"
#include "drivers/fb_drv.h"
#include "drivers/nvidia-tegra/gr2d.h"

namespace fb::tegra {

namespace {

constexpr uint32_t kOpWords = 17, kBatchWords = 4096;

struct Batch {
    Driver* drv = nullptr;
    Stream s;
    uint32_t last_fence = 0; // of the newest submit
    bool open = false;
};
Batch g_batch;

bool submit() {
    if (!g_batch.open) return true;
    g_batch.open = false;
    Device& d = g_batch.drv->dev;
    if (!g_batch.s.n) {
        // Nothing written: the chunk goes back with an empty job (keeps its fence ordering simple)
        g_batch.s.push(op::kNop);
    }
    return stream_submit(d, d.gr2d, kClassGr2d, g_batch.s, g_batch.last_fence);
}

Stream* room() {
    if (g_batch.open && g_batch.s.room() < kOpWords && !submit()) return nullptr;
    if (!g_batch.open) {
        if (!stream_begin(g_batch.drv->dev, g_batch.s, kBatchWords)) return nullptr;
        g_batch.open = true;
    }
    return &g_batch.s;
}

bool in_vram(const FbDev* fb, uint64_t off, uint64_t bytes) { return off <= fb->vram_bytes && bytes <= fb->vram_bytes - off; }

Surface surface(const FbDev* fb, uint64_t off, uint32_t pitch, uint32_t cpp, uint32_t rows) {
    Surface s;
    s.iova = g_batch.drv->iova(off);
    s.pitch = pitch, s.cpp = cpp, s.width = pitch / cpp, s.height = rows;
    if (!in_vram(fb, off, uint64_t{pitch} * rows)) s.iova = 0;
    return s;
}

bool fill(FbDev* fb, uint64_t off, uint32_t pitch, uint32_t cpp, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
          uint32_t pixel) {
    const Surface s = surface(fb, off, pitch, cpp, y + h);
    Stream* st = s.iova ? room() : nullptr;
    return st && gr2d_fill(*st, s, x, y, w, h, pixel);
}

bool copy(FbDev* fb, uint64_t doff, uint32_t dpitch, uint64_t soff, uint32_t spitch, uint32_t cpp, uint32_t dx,
          uint32_t dy, uint32_t sx, uint32_t sy, uint32_t w, uint32_t h) {
    const Surface d = surface(fb, doff, dpitch, cpp, dy + h), s = surface(fb, soff, spitch, cpp, sy + h);
    Stream* st = d.iova && s.iova ? room() : nullptr;
    // Overlap is handled when both are one surface: the same base and pitch
    if (st && d.iova != s.iova) {
        const uint64_t dend = doff + uint64_t{dpitch} * (dy + h), send = soff + uint64_t{spitch} * (sy + h);
        if (doff < send && soff < dend) return false;
    }
    return st && gr2d_copy(*st, d, dx, dy, s, sx, sy, w, h);
}

bool fill_rect(FbDev* fb, uint32_t off, uint32_t pitch_px, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t rgb) {
    const uint32_t cpp = fb->bpp / 8u;
    return fill(fb, off, pitch_px * cpp, cpp, x, y, w, h, rgb);
}

bool blit_2d(FbDev* fb, uint32_t doff, uint32_t soff, uint32_t pitch_px, uint32_t dx, uint32_t dy, uint32_t sx,
             uint32_t sy, uint32_t w, uint32_t h) {
    const uint32_t cpp = fb->bpp / 8u;
    return copy(fb, doff, pitch_px * cpp, soff, pitch_px * cpp, cpp, dx, dy, sx, sy, w, h);
}

bool fill_area(FbDev* fb, const Area& dst, uint32_t w, uint32_t h, uint32_t bytes, uint32_t pixel) {
    return fill(fb, dst.off, dst.pitch, bytes, dst.x, dst.y, w, h, pixel);
}

bool copy_area(FbDev* fb, const Area& dst, const Area& src, uint32_t w, uint32_t h, uint32_t bytes) {
    return copy(fb, dst.off, dst.pitch, src.off, src.pitch, bytes, dst.x, dst.y, src.x, src.y, w, h);
}

void flush(FbDev*) { (void)submit(); }

void wait_idle(FbDev*) {
    (void)submit();
    Device& d = g_batch.drv->dev;
    (void)wait_fence(d, d.gr2d, d.gr2d.fence);
}

} // namespace

void attach_2d(FbDev& fb, Driver& drv) {
    g_batch = Batch{};
    g_batch.drv = &drv;
    fb.hw_fill_rect = fill_rect;
    fb.hw_blit_2d = blit_2d;
    fb.hw_fill_area = fill_area;
    fb.hw_copy_area = copy_area;
    fb.hw_flush = flush;
    fb.hw_wait_idle = wait_idle;
}

bool gr2d_idle(Driver& drv) {
    (void)submit();
    return wait_fence(drv.dev, drv.dev.gr2d, drv.dev.gr2d.fence);
}

uint32_t gr2d_flush(Driver& drv) {
    (void)submit();
    return drv.dev.gr2d.fence;
}

} // namespace fb::tegra
