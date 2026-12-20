// amd-r600: r600_display
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "r600_internal.h"
#include "drivers/amd-common/avivo_display.h"

namespace fb::r600 {


bool r600_hw_set_mode(FbDev* self, uint32_t width, uint32_t height, uint32_t bpp) {
    auto* d = reinterpret_cast<R600Dev*>(self);
    if (bpp != 32u) return false;

    const VesaModeTiming* m = find_vesa_mode(width, height);
    if (!m) return false;

    const uint32_t pitch_px = (width + 63u) & ~63u;
    const uint32_t pitch_bytes = pitch_px * 4u;
    const size_t fb_bytes = static_cast<size_t>(pitch_bytes) * height;
    if (fb_bytes > d->base.vram_bytes) return false;

    // Disable VGA & lock CRTC updates
    w32(d, kRegD1VgaControl, 0u);
    w32(d, kRegVgaRenderControl, 0u);
    w32(d, kRegD1CrtcUpdateLock, 1u);
    w32(d, kRegD1CrtcControl, 0u);
    spin_delay(5000u);

    (void)r600_set_pll(d, m->dotclk_khz);

    // Program AVIVO D1CRTC timings & D1GRPH primary surface (32bpp ARGB8888 linear)
    amd_common::avivo_program_crtc_timing(d->mmio, amd_common::kAvivoRegs, *m);
    amd_common::avivo_program_grph_surface(d->mmio, amd_common::kAvivoRegs,
                                           d->vram_mc_base, pitch_px, width, height);

    w32(d, kRegD1ModeDesktopSize, (width << 16) | height);
    w32(d, kRegD1ModeViewportStart, 0u);
    w32(d, kRegD1ModeViewportSize, (width << 16) | height);

    w32(d, kRegD1CrtcControl, 1u); // CRTC_MASTER_EN
    w32(d, kRegD1CrtcUpdateLock, 0u);

    d->base.width    = width;
    d->base.height   = height;
    d->base.pitch    = pitch_bytes;
    d->base.bpp      = 32u;
    d->base.fb_bytes = fb_bytes;
    return true;
}

bool r600_hw_set_scanout(FbDev* self, uint32_t vram_off, bool vsync) {
    auto* d = reinterpret_cast<R600Dev*>(self);
    if (vram_off >= d->base.vram_bytes) return false;

    amd_common::avivo_flip_scanout(d->mmio, amd_common::kAvivoRegs,
                                   d->vram_mc_base + vram_off, vsync);
    return true;
}

bool r600_hw_cursor_set(FbDev* self, const uint32_t* argb64x64, uint32_t hot_x, uint32_t hot_y) {
    auto* d = reinterpret_cast<R600Dev*>(self);
    if (d->cursor_va == 0) return false;
    amd_common::avivo_upload_cursor_64x64(d->cursor_va, argb64x64);
    asm volatile("" ::: "memory");
    d->cur_hot_x = hot_x & 63u;
    d->cur_hot_y = hot_y & 63u;

    amd_common::avivo_cursor_set(d->mmio, amd_common::kAvivoRegs,
                                 d->vram_mc_base + d->cursor_vram_off,
                                 d->cur_hot_x, d->cur_hot_y, d->cur_visible);
    return true;
}

bool r600_hw_cursor_move(FbDev* self, int32_t x, int32_t y, bool visible) {
    auto* d = reinterpret_cast<R600Dev*>(self);
    d->cur_x = x;
    d->cur_y = y;
    d->cur_visible = visible;

    amd_common::avivo_cursor_move(d->mmio, amd_common::kAvivoRegs, x, y, visible);
    return true;
}

// --- Dynamic Vertex Buffer Pool Allocator ---
uint64_t r600_alloc_vb(R600Dev* d, uint32_t bytes, volatile uint32_t** out_cpu) {
    const uint32_t aligned = (bytes + 63u) & ~63u;
    if (d->vb_write_off + aligned > kVbPoolBytes) {
        d->vb_write_off = 0u;
    }
    const uint32_t off = d->vb_write_off;
    d->vb_write_off += aligned;
    *out_cpu = reinterpret_cast<volatile uint32_t*>(d->vb_va + off);
    return d->vram_mc_base + d->vb_vram_off + off;
}

} // namespace fb::r600
