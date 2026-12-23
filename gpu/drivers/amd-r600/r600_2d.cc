// amd-r600: r600_2d
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "r600_internal.h"

namespace fb::r600 {


bool r600_hw_blit_2d(FbDev* self, uint32_t dst_vram_off, uint32_t src_vram_off, uint32_t pitch_px,
                     uint32_t dx, uint32_t dy, uint32_t sx, uint32_t sy, uint32_t w, uint32_t h) {
    auto* d = reinterpret_cast<R600Dev*>(self);
    if (!d->ring_ready || w == 0u || h == 0u || pitch_px == 0u) return false;
    if (dst_vram_off >= d->base.vram_bytes || src_vram_off >= d->base.vram_bytes) return false;

    const uint32_t src_h = (sy + h > d->base.height) ? (sy + h) : d->base.height;
    const uint32_t dst_h = (dy + h > d->base.height) ? (dy + h) : d->base.height;
    const float inv_w = 1.0f / static_cast<float>(pitch_px);
    const float inv_h = 1.0f / static_cast<float>(src_h);

    volatile uint32_t* vb = nullptr;
    const uint64_t vb_mc = r600_alloc_vb(d, 3u * 32u, &vb);
    const float px[3] = {static_cast<float>(dx), static_cast<float>(dx + w), static_cast<float>(dx)};
    const float py[3] = {static_cast<float>(dy), static_cast<float>(dy),     static_cast<float>(dy + h)};
    const float tu[3] = {static_cast<float>(sx) * inv_w, static_cast<float>(sx + w) * inv_w, static_cast<float>(sx) * inv_w};
    const float tv[3] = {static_cast<float>(sy) * inv_h, static_cast<float>(sy) * inv_h,     static_cast<float>(sy + h) * inv_h};
    for (uint32_t i = 0; i < 3u; ++i) {
        vb[i * 8u + 0u] = abi::cpu_to_le32(f2u(px[i]));
        vb[i * 8u + 1u] = abi::cpu_to_le32(f2u(py[i]));
        vb[i * 8u + 2u] = abi::cpu_to_le32(f2u(0.0f));
        vb[i * 8u + 3u] = abi::cpu_to_le32(f2u(1.0f));
        vb[i * 8u + 4u] = abi::cpu_to_le32(0xFFFFFFFFu);
        vb[i * 8u + 5u] = 0u;
        vb[i * 8u + 6u] = abi::cpu_to_le32(f2u(tu[i]));
        vb[i * 8u + 7u] = abi::cpu_to_le32(f2u(tv[i]));
    }

    if (!r600_ring_wait_space(d, 256u)) return false;
    r600_emit_static_init(d);
    auto emit = [d](uint32_t dw) { r600_ring_emit(d, dw); };

    pm4_surface_sync(emit, kCoherCbActionEna | kCoherTcActionEna, 0xFFFFFFFFu, 0u);
    r600_emit_cb_surface(d, dst_vram_off, pitch_px, dst_h);
    pm4_set_context_reg(emit, kCtxCbTargetMask, 0xFu);
    pm4_set_context_reg(emit, kCtxCbShaderMask, 0xFu);
    pm4_set_context_reg(emit, kCtxCbColorControl, 0xCCu << 16);
    pm4_set_context_reg(emit, kCtxDbDepthControl, 0u);
    pm4_set_context_reg(emit, kCtxSxAlphaTestControl, 0u);

    const uint32_t tl = (1u << 31);
    const uint32_t br = (pitch_px & 0x3FFFu) | ((dst_h & 0x3FFFu) << 16);
    pm4_set_context_reg(emit, kCtxPaScWindowScissorTl, tl);
    pm4_set_context_reg(emit, kCtxPaScWindowScissorBr, br);
    pm4_set_context_reg(emit, kCtxPaScGenericScissorTl, tl);
    pm4_set_context_reg(emit, kCtxPaScGenericScissorBr, br);
    pm4_set_context_reg(emit, kCtxPaScVportScissor0Tl, tl);
    pm4_set_context_reg(emit, kCtxPaScVportScissor0Br, br);

    const uint8_t saved_fmt = d->tex_fmt[0];
    d->tex_fmt[0] = 0u;
    r600_emit_tex_unit(d, 0u, src_vram_off, pitch_px, src_h, false, true, true, false, false, false);
    d->tex_fmt[0] = saved_fmt;

    const uint64_t fs_mc = d->vram_mc_base + d->shader_vram_off + kShFsTex1;
    const uint64_t ps_mc = d->vram_mc_base + d->shader_vram_off + kShPsBlit2d;
    pm4_set_context_reg(emit, kCtxSqPgmStartFs, static_cast<uint32_t>(fs_mc >> 8));
    pm4_set_context_reg(emit, kCtxSqPgmStartPs, static_cast<uint32_t>(ps_mc >> 8));
    pm4_set_context_reg(emit, kCtxSqPgmResourcesPs, (4u << 0) | (1u << 8));
    r600_emit_vb_resource(d, vb_mc, 3u * 32u, 32u);

    r600_emit_draw(d, kVgtPrimRectList, 3u);
    pm4_surface_sync(emit, kCoherCbActionEna | kCoherCb0DestBaseEna,
                     static_cast<uint32_t>((static_cast<uint64_t>(pitch_px) * dst_h * 4u + 255u) >> 8),
                     static_cast<uint32_t>((d->vram_mc_base + dst_vram_off) >> 8));
    r600_ring_commit(d);
    return true;
}

bool r600_hw_blit_mono1bpp(FbDev* self, uint32_t dst_vram_off, uint32_t pitch_px,
                           uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                           uint32_t fg_rgb, uint32_t bg_rgb,
                           const uint8_t* bits, size_t bits_len) {
    auto* d = reinterpret_cast<R600Dev*>(self);
    if (!d->ring_ready || !bits || w == 0u || h == 0u || pitch_px == 0u || d->mono_va == 0) return false;
    const uint32_t tex_pitch = (w + 7u) & ~7u;
    if (static_cast<size_t>(tex_pitch) * h * 4u > kMonoScratchBytes) return false;
    const size_t row_bytes = (w + 7u) >> 3;
    if (row_bytes * h > bits_len) return false;

    auto* scratch = reinterpret_cast<volatile uint32_t*>(d->mono_va);
    const uint32_t fg = abi::cpu_to_le32(fg_rgb | 0xFF000000u);
    const uint32_t bg = abi::cpu_to_le32(bg_rgb | 0xFF000000u);
    for (uint32_t row = 0; row < h; ++row) {
        const uint8_t* srow = bits + row * row_bytes;
        volatile uint32_t* drow = scratch + row * tex_pitch;
        for (uint32_t col = 0; col < w; ++col) {
            const bool set = ((srow[col >> 3] >> (7u - (col & 7u))) & 1u) != 0u;
            drow[col] = set ? fg : bg;
        }
    }
    asm volatile("" ::: "memory");

    // Blit from mono scratch texture into destination surface
    const float inv_w = 1.0f / static_cast<float>(tex_pitch);
    const float inv_h = 1.0f / static_cast<float>(h);
    volatile uint32_t* vb = nullptr;
    const uint64_t vb_mc = r600_alloc_vb(d, 3u * 32u, &vb);
    const float px[3] = {static_cast<float>(x), static_cast<float>(x + w), static_cast<float>(x)};
    const float py[3] = {static_cast<float>(y), static_cast<float>(y),     static_cast<float>(y + h)};
    const float tu[3] = {0.0f, static_cast<float>(w) * inv_w, 0.0f};
    const float tv[3] = {0.0f, 0.0f, static_cast<float>(h) * inv_h};
    for (uint32_t i = 0; i < 3u; ++i) {
        vb[i * 8u + 0u] = abi::cpu_to_le32(f2u(px[i]));
        vb[i * 8u + 1u] = abi::cpu_to_le32(f2u(py[i]));
        vb[i * 8u + 2u] = abi::cpu_to_le32(f2u(0.0f));
        vb[i * 8u + 3u] = abi::cpu_to_le32(f2u(1.0f));
        vb[i * 8u + 4u] = abi::cpu_to_le32(0xFFFFFFFFu);
        vb[i * 8u + 5u] = 0u;
        vb[i * 8u + 6u] = abi::cpu_to_le32(f2u(tu[i]));
        vb[i * 8u + 7u] = abi::cpu_to_le32(f2u(tv[i]));
    }

    if (!r600_ring_wait_space(d, 256u)) return false;
    r600_emit_static_init(d);
    auto emit = [d](uint32_t dw) { r600_ring_emit(d, dw); };

    const uint32_t dst_h = (y + h > d->base.height) ? (y + h) : d->base.height;
    pm4_surface_sync(emit, kCoherTcActionEna, 0xFFFFFFFFu, 0u);
    r600_emit_cb_surface(d, dst_vram_off, pitch_px, dst_h);
    pm4_set_context_reg(emit, kCtxCbTargetMask, 0xFu);
    pm4_set_context_reg(emit, kCtxCbShaderMask, 0xFu);
    pm4_set_context_reg(emit, kCtxCbColorControl, 0xCCu << 16);
    pm4_set_context_reg(emit, kCtxDbDepthControl, 0u);
    pm4_set_context_reg(emit, kCtxSxAlphaTestControl, 0u);

    const uint8_t saved_fmt = d->tex_fmt[0];
    d->tex_fmt[0] = 0u;
    r600_emit_tex_unit(d, 0u, d->mono_vram_off, tex_pitch, h, false, true, true, false, false, false);
    d->tex_fmt[0] = saved_fmt;

    const uint64_t fs_mc = d->vram_mc_base + d->shader_vram_off + kShFsTex1;
    const uint64_t ps_mc = d->vram_mc_base + d->shader_vram_off + kShPsBlit2d;
    pm4_set_context_reg(emit, kCtxSqPgmStartFs, static_cast<uint32_t>(fs_mc >> 8));
    pm4_set_context_reg(emit, kCtxSqPgmStartPs, static_cast<uint32_t>(ps_mc >> 8));
    pm4_set_context_reg(emit, kCtxSqPgmResourcesPs, (4u << 0) | (1u << 8));
    r600_emit_vb_resource(d, vb_mc, 3u * 32u, 32u);

    r600_emit_draw(d, kVgtPrimRectList, 3u);
    pm4_surface_sync(emit, kCoherCbActionEna | kCoherCb0DestBaseEna,
                     static_cast<uint32_t>((static_cast<uint64_t>(pitch_px) * dst_h * 4u + 255u) >> 8),
                     static_cast<uint32_t>((d->vram_mc_base + dst_vram_off) >> 8));
    r600_ring_commit(d);
    return true;
}

} // namespace fb::r600
