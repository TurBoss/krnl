// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
// Shared AMD AVIVO (R500/R600/R700) & DCE (GCN SI/CIK/VI) display modeset, scanout flip & 64x64 cursor helpers.
#pragma once

#include <stdint.h>

#include "abi/endian.h"
#include "drivers/common/gpu_util.h"
#include "drivers/common/mode.h"

namespace fb::amd_common {

struct AvivoDisplayRegs {
    uintptr_t crtc_h_total;
    uintptr_t crtc_h_blank_start_end;
    uintptr_t crtc_h_sync_a;
    uintptr_t crtc_h_sync_a_cntl;
    uintptr_t crtc_v_total;
    uintptr_t crtc_v_blank_start_end;
    uintptr_t crtc_v_sync_a;
    uintptr_t crtc_v_sync_a_cntl;
    uintptr_t crtc_interlace_cntl;
    uintptr_t crtc_blank_control;

    uintptr_t grph_enable;
    uintptr_t grph_control;
    uintptr_t grph_swap_cntl;
    uintptr_t grph_primary_addr;
    uintptr_t grph_primary_addr_hi;
    uintptr_t grph_secondary_addr;
    uintptr_t grph_secondary_addr_hi;
    uintptr_t grph_pitch;
    uintptr_t grph_surf_off_x;
    uintptr_t grph_surf_off_y;
    uintptr_t grph_x_start;
    uintptr_t grph_y_start;
    uintptr_t grph_x_end;
    uintptr_t grph_y_end;
    uintptr_t grph_update;
    uintptr_t grph_flip_control;
    uint32_t  grph_update_pending_bit;

    uintptr_t cur_control;
    uintptr_t cur_surface_addr;
    uintptr_t cur_surface_addr_hi;
    uintptr_t cur_size;
    uintptr_t cur_position;
    uintptr_t cur_hot_spot;
    uintptr_t cur_update;
};

// AVIVO (R500 / R600 / R700) D1CRTC / D1GRPH / D1CUR register map
inline constexpr AvivoDisplayRegs kAvivoRegs = {
    0x6000u, 0x6004u, 0x6008u, 0x600Cu,
    0x6020u, 0x6024u, 0x6028u, 0x602Cu,
    0x6088u, 0x6084u,

    0x6100u, 0x6104u, 0u,
    0x6110u, 0u, 0x6118u, 0u,
    0x6120u, 0x6124u, 0x6128u,
    0x612Cu, 0x6130u, 0x6134u, 0x6138u,
    0x6144u, 0x6148u, 1u << 8,

    0x6400u, 0x6408u, 0u,
    0x6410u, 0x6414u, 0x6418u, 0x6424u,
};

// DCE 6 / 8 / 10 (GCN SI / CIK / VI) CRTC / GRPH / CUR register map (pipe 0 base; add pipe_off)
inline constexpr AvivoDisplayRegs kDceRegs = {
    0x6E00u, 0x6E04u, 0x6E08u, 0x6E0Cu,
    0x6E1Cu, 0x6E34u, 0x6E38u, 0x6E3Cu,
    0x6E78u, 0x6E74u,

    0x6800u, 0x6804u, 0x680Cu,
    0x6810u, 0x681Cu, 0x6814u, 0x6820u,
    0x6818u, 0x6824u, 0x6828u,
    0x682Cu, 0x6830u, 0x6834u, 0x6838u,
    0x6844u, 0x6848u, 1u << 2,

    0x6998u, 0x699Cu, 0x69A4u,
    0x69A0u, 0x69A8u, 0x69ACu, 0x69B8u,
};

inline void avivo_program_crtc_timing(uintptr_t mmio, const AvivoDisplayRegs& r,
                                      const VesaModeTiming& m, uintptr_t pipe_off = 0u) {
    const uint32_t h_blank_start = m.h_total - m.h_sync_start + m.w;
    const uint32_t h_blank_end   = m.h_total - m.h_sync_start;
    const uint32_t v_blank_start = m.v_total - m.v_sync_start + m.h;
    const uint32_t v_blank_end   = m.v_total - m.v_sync_start;

    mmio_w32(mmio, r.crtc_h_total + pipe_off, m.h_total - 1u);
    mmio_w32(mmio, r.crtc_h_blank_start_end + pipe_off, (h_blank_end << 16) | (h_blank_start & 0xFFFFu));
    mmio_w32(mmio, r.crtc_h_sync_a + pipe_off, (m.h_sync_end - m.h_sync_start) << 16);
    mmio_w32(mmio, r.crtc_h_sync_a_cntl + pipe_off, m.hsync_pos ? 0u : 1u);

    mmio_w32(mmio, r.crtc_v_total + pipe_off, m.v_total - 1u);
    mmio_w32(mmio, r.crtc_v_blank_start_end + pipe_off, (v_blank_end << 16) | (v_blank_start & 0xFFFFu));
    mmio_w32(mmio, r.crtc_v_sync_a + pipe_off, (m.v_sync_end - m.v_sync_start) << 16);
    mmio_w32(mmio, r.crtc_v_sync_a_cntl + pipe_off, m.vsync_pos ? 0u : 1u);
    mmio_w32(mmio, r.crtc_interlace_cntl + pipe_off, 0u);
    mmio_w32(mmio, r.crtc_blank_control + pipe_off, 0u);
}

inline void avivo_program_grph_surface(uintptr_t mmio, const AvivoDisplayRegs& r,
                                       uint64_t fb_mc, uint32_t pitch_px,
                                       uint32_t width, uint32_t height, uintptr_t pipe_off = 0u) {
    const uint32_t fb_mc_lo = static_cast<uint32_t>(fb_mc & 0xFFFFFF00u);
    const uint32_t fb_mc_hi = static_cast<uint32_t>((fb_mc >> 32) & 0xFFu);

    mmio_w32(mmio, r.grph_enable + pipe_off, 1u);
    mmio_w32(mmio, r.grph_control + pipe_off, (2u << 0) | (0u << 8)); // 32bpp ARGB8888 linear
    if (r.grph_swap_cntl != 0u) {
        mmio_w32(mmio, r.grph_swap_cntl + pipe_off, 0u);
    }
    if (r.grph_primary_addr_hi != 0u) {
        mmio_w32(mmio, r.grph_primary_addr_hi + pipe_off, fb_mc_hi);
    }
    mmio_w32(mmio, r.grph_primary_addr + pipe_off, fb_mc_lo);
    if (r.grph_secondary_addr_hi != 0u) {
        mmio_w32(mmio, r.grph_secondary_addr_hi + pipe_off, fb_mc_hi);
    }
    mmio_w32(mmio, r.grph_secondary_addr + pipe_off, fb_mc_lo);
    mmio_w32(mmio, r.grph_pitch + pipe_off, pitch_px);
    mmio_w32(mmio, r.grph_surf_off_x + pipe_off, 0u);
    mmio_w32(mmio, r.grph_surf_off_y + pipe_off, 0u);
    mmio_w32(mmio, r.grph_x_start + pipe_off, 0u);
    mmio_w32(mmio, r.grph_y_start + pipe_off, 0u);
    mmio_w32(mmio, r.grph_x_end + pipe_off, width);
    mmio_w32(mmio, r.grph_y_end + pipe_off, height);
}

inline void avivo_wait_grph_update(uintptr_t mmio, const AvivoDisplayRegs& r,
                                   uint32_t max_spins = 200000u, uintptr_t pipe_off = 0u) {
    for (uint32_t i = 0; i < max_spins; ++i) {
        if ((mmio_r32(mmio, r.grph_update + pipe_off) & r.grph_update_pending_bit) == 0u) break;
        asm volatile("" ::: "memory");
    }
}

inline void avivo_flip_scanout(uintptr_t mmio, const AvivoDisplayRegs& r,
                               uint64_t surf_mc, bool vsync, uintptr_t pipe_off = 0u) {
    const uint32_t surf_lo = static_cast<uint32_t>(surf_mc & 0xFFFFFF00u);
    const uint32_t surf_hi = static_cast<uint32_t>((surf_mc >> 32) & 0xFFu);

    mmio_w32(mmio, r.grph_flip_control + pipe_off, vsync ? 0u : 1u);
    mmio_w32(mmio, r.grph_update + pipe_off, 1u << 16); // LOCK
    if (r.grph_primary_addr_hi != 0u) {
        mmio_w32(mmio, r.grph_primary_addr_hi + pipe_off, surf_hi);
    }
    mmio_w32(mmio, r.grph_primary_addr + pipe_off, surf_lo);
    if (r.grph_secondary_addr_hi != 0u) {
        mmio_w32(mmio, r.grph_secondary_addr_hi + pipe_off, surf_hi);
    }
    mmio_w32(mmio, r.grph_secondary_addr + pipe_off, surf_lo);
    mmio_w32(mmio, r.grph_update + pipe_off, 0u); // UNLOCK

    if (vsync) {
        avivo_wait_grph_update(mmio, r, 200000u, pipe_off);
    }
}

inline void avivo_upload_cursor_64x64(uintptr_t cursor_va, const uint32_t* argb64x64) {
    auto* dst = reinterpret_cast<volatile uint32_t*>(cursor_va);
    if (argb64x64) {
        for (uint32_t i = 0; i < 64u * 64u; ++i) dst[i] = abi::cpu_to_le32(argb64x64[i]);
    } else {
        for (uint32_t i = 0; i < 64u * 64u; ++i) dst[i] = 0u;
    }
}

inline void avivo_cursor_set(uintptr_t mmio, const AvivoDisplayRegs& r,
                             uint64_t cur_mc, uint32_t hot_x, uint32_t hot_y,
                             bool visible, uintptr_t pipe_off = 0u, uintptr_t alpha_ctl_reg = 0u) {
    mmio_w32(mmio, r.cur_update + pipe_off, 1u << 16);
    if (alpha_ctl_reg != 0u) {
        mmio_w32(mmio, alpha_ctl_reg + pipe_off, mmio_r32(mmio, alpha_ctl_reg + pipe_off) | 1u);
    }
    if (r.cur_surface_addr_hi != 0u) {
        mmio_w32(mmio, r.cur_surface_addr_hi + pipe_off, static_cast<uint32_t>((cur_mc >> 32) & 0xFFu));
    }
    mmio_w32(mmio, r.cur_surface_addr + pipe_off, static_cast<uint32_t>(cur_mc & 0xFFFFFF00u));
    mmio_w32(mmio, r.cur_size + pipe_off, (63u << 16) | 63u);
    mmio_w32(mmio, r.cur_hot_spot + pipe_off, ((hot_x & 63u) << 16) | (hot_y & 63u));
    mmio_w32(mmio, r.cur_control + pipe_off, (visible ? 1u : 0u) | (2u << 8)); // 24bpp + premult alpha
    mmio_w32(mmio, r.cur_update + pipe_off, 0u);
}

inline void avivo_cursor_move(uintptr_t mmio, const AvivoDisplayRegs& r,
                              int32_t x, int32_t y, bool visible, uintptr_t pipe_off = 0u) {
    const uint32_t cx = (x < 0) ? 0u : static_cast<uint32_t>(x);
    const uint32_t cy = (y < 0) ? 0u : static_cast<uint32_t>(y);
    mmio_w32(mmio, r.cur_update + pipe_off, 1u << 16);
    mmio_w32(mmio, r.cur_position + pipe_off, ((cx & 0xFFFFu) << 16) | (cy & 0xFFFFu));
    mmio_w32(mmio, r.cur_control + pipe_off, (visible ? 1u : 0u) | (2u << 8));
    mmio_w32(mmio, r.cur_update + pipe_off, 0u);
}

inline void avivo_cursor_move_clipped(uintptr_t mmio, const AvivoDisplayRegs& r,
                                      int32_t x, int32_t y, uint32_t hot_x, uint32_t hot_y,
                                      bool visible, uintptr_t pipe_off = 0u) {
    int32_t px = x - static_cast<int32_t>(hot_x);
    int32_t py = y - static_cast<int32_t>(hot_y);
    uint32_t xorig = 0u, yorig = 0u;
    if (px < 0) {
        xorig = (-px > 63) ? 63u : static_cast<uint32_t>(-px);
        px = 0;
    }
    if (py < 0) {
        yorig = (-py > 63) ? 63u : static_cast<uint32_t>(-py);
        py = 0;
    }
    mmio_w32(mmio, r.cur_update + pipe_off, 1u << 16);
    mmio_w32(mmio, r.cur_position + pipe_off, ((static_cast<uint32_t>(px) & 0xFFFFu) << 16) |
                                              (static_cast<uint32_t>(py) & 0xFFFFu));
    mmio_w32(mmio, r.cur_hot_spot + pipe_off, (xorig << 16) | yorig);
    mmio_w32(mmio, r.cur_size + pipe_off, (63u << 16) | 63u);
    mmio_w32(mmio, r.cur_control + pipe_off, (visible ? 1u : 0u) | (2u << 8));
    mmio_w32(mmio, r.cur_update + pipe_off, 0u);
}

} // namespace fb::amd_common
