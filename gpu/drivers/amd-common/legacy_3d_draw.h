// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
// Shared AMD legacy 3D state & PM4 triangle batch draw hook templates (Radeon/R300/R600/GCN).
#pragma once

#include <stdint.h>

#include "abi/endian.h"
#include "drivers/common/gpu_util.h"
#include "drivers/fb_drv.h"

namespace fb::amd_common {

template <class Dev>
void amd_set_3d_state(FbDev* self, uint32_t state_flags,
                      uint32_t sx, uint32_t sy, uint32_t sw, uint32_t sh) {
    auto* d = reinterpret_cast<Dev*>(self);
    if constexpr (requires { d->state_dirty; }) {
        if (d->state_flags == state_flags && d->sc_x == sx && d->sc_y == sy &&
            d->sc_w == sw && d->sc_h == sh) {
            return;
        }
        d->state_dirty = true;
    }
    d->state_flags = state_flags;
    d->sc_x = sx;
    d->sc_y = sy;
    d->sc_w = sw;
    d->sc_h = sh;
}

template <class Traits>
bool amd_pm4_draw_gouraud_tri(FbDev* self, uint32_t dst_vram_off, uint32_t pitch_px,
                              uint32_t z_vram_off, bool z_write,
                              int32_t x0, int32_t y0, int32_t z0, uint32_t rgb0,
                              int32_t x1, int32_t y1, int32_t z1, uint32_t rgb1,
                              int32_t x2, int32_t y2, int32_t z2, uint32_t rgb2) {
    auto* d = reinterpret_cast<typename Traits::Dev*>(self);
    if (!d->ring_ready || pitch_px == 0u || dst_vram_off >= d->base.vram_bytes) return false;
    if (z_vram_off != 0xFFFFFFFFu && z_vram_off >= d->base.vram_bytes) return false;

    Traits::reserve_vb(d, 3u * 24u, 0u);
    volatile uint32_t* vb = nullptr;
    const uint64_t vb_mc = Traits::alloc_vb(d, 3u * 24u, &vb);
    const int32_t xs[3] = {x0, x1, x2}, ys[3] = {y0, y1, y2}, zs[3] = {z0, z1, z2};
    const uint32_t cs[3] = {rgb0, rgb1, rgb2};
    for (uint32_t i = 0; i < 3u; ++i) {
        vb[i * 6u + 0u] = abi::cpu_to_le32(f2u(static_cast<float>(xs[i])));
        vb[i * 6u + 1u] = abi::cpu_to_le32(f2u(static_cast<float>(ys[i])));
        vb[i * 6u + 2u] = abi::cpu_to_le32(f2u(static_cast<float>(zs[i]) / 65535.0f));
        vb[i * 6u + 3u] = abi::cpu_to_le32(f2u(1.0f));
        vb[i * 6u + 4u] = abi::cpu_to_le32(cs[i]);
        vb[i * 6u + 5u] = 0u;
    }

    if (!Traits::ring_wait_space(d, Traits::kRingWaitDwords)) return false;
    Traits::emit_3d_state(d, dst_vram_off, pitch_px, z_vram_off, z_write,
                          0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, vb_mc, 3u * 24u, 24u);
    Traits::emit_draw_tris(d, 3u);
    Traits::post_draw(d);
    return true;
}

template <class Traits>
bool amd_pm4_draw_tex_tri(FbDev* self, uint32_t dst_vram_off, uint32_t pitch_px,
                          uint32_t z_vram_off, bool z_write,
                          uint32_t tex_vram_off, uint32_t tex_w, uint32_t tex_h,
                          int32_t x0, int32_t y0, int32_t z0, uint32_t rgb0, int32_t u0, int32_t v0, int32_t q0,
                          int32_t x1, int32_t y1, int32_t z1, uint32_t rgb1, int32_t u1, int32_t v1, int32_t q1,
                          int32_t x2, int32_t y2, int32_t z2, uint32_t rgb2, int32_t u2, int32_t v2, int32_t q2) {
    auto* d = reinterpret_cast<typename Traits::Dev*>(self);
    if (!d->ring_ready || pitch_px == 0u || tex_w == 0u || tex_h == 0u) return false;
    if (dst_vram_off >= d->base.vram_bytes || tex_vram_off >= d->base.vram_bytes) return false;
    if (z_vram_off != 0xFFFFFFFFu && z_vram_off >= d->base.vram_bytes) return false;

    const float inv_uv = 1.0f / 65536.0f;
    Traits::reserve_vb(d, 3u * 32u, 1u);
    volatile uint32_t* vb = nullptr;
    const uint64_t vb_mc = Traits::alloc_vb(d, 3u * 32u, &vb);
    const int32_t xs[3] = {x0, x1, x2}, ys[3] = {y0, y1, y2}, zs[3] = {z0, z1, z2};
    const int32_t us[3] = {u0, u1, u2}, vs[3] = {v0, v1, v2}, qs[3] = {q0, q1, q2};
    const uint32_t cs[3] = {rgb0, rgb1, rgb2};
    for (uint32_t i = 0; i < 3u; ++i) {
        const float rhw = (qs[i] != 0) ? (static_cast<float>(qs[i]) * inv_uv) : 1.0f;
        vb[i * 8u + 0u] = abi::cpu_to_le32(f2u(static_cast<float>(xs[i])));
        vb[i * 8u + 1u] = abi::cpu_to_le32(f2u(static_cast<float>(ys[i])));
        vb[i * 8u + 2u] = abi::cpu_to_le32(f2u(static_cast<float>(zs[i]) / 65535.0f));
        vb[i * 8u + 3u] = abi::cpu_to_le32(f2u(rhw));
        vb[i * 8u + 4u] = abi::cpu_to_le32(cs[i]);
        vb[i * 8u + 5u] = 0u;
        vb[i * 8u + 6u] = abi::cpu_to_le32(f2u(static_cast<float>(us[i]) * inv_uv));
        vb[i * 8u + 7u] = abi::cpu_to_le32(f2u(static_cast<float>(vs[i]) * inv_uv));
    }

    if (!Traits::ring_wait_space(d, Traits::kRingWaitDwords)) return false;
    Traits::emit_3d_state(d, dst_vram_off, pitch_px, z_vram_off, z_write,
                          1u, tex_vram_off, tex_w, tex_h, 0u, 0u, 0u, 0u, vb_mc, 3u * 32u, 32u);
    Traits::emit_draw_tris(d, 3u);
    Traits::post_draw(d);
    return true;
}

template <class Traits>
bool amd_pm4_draw_tex_tris(FbDev* self, uint32_t dst_vram_off, uint32_t pitch_px,
                           uint32_t z_vram_off, bool z_write,
                           uint32_t tex_vram_off, uint32_t tex_w, uint32_t tex_h,
                           const abi::GpuTexVertex3dZ* verts, uint32_t tri_count) {
    auto* d = reinterpret_cast<typename Traits::Dev*>(self);
    if (!d->ring_ready || !verts || tri_count == 0u || pitch_px == 0u || tex_w == 0u || tex_h == 0u) return false;
    if (dst_vram_off >= d->base.vram_bytes || tex_vram_off >= d->base.vram_bytes) return false;
    if (z_vram_off != 0xFFFFFFFFu && z_vram_off >= d->base.vram_bytes) return false;

    const float inv_uv = 1.0f / 65536.0f;
    const uint32_t max_batch = 512u;
    uint32_t done = 0u;
    while (done < tri_count) {
        const uint32_t batch = (tri_count - done > max_batch) ? max_batch : (tri_count - done);
        const uint32_t vcount = batch * 3u;
        Traits::reserve_vb(d, vcount * 32u, 1u);
        volatile uint32_t* vb = nullptr;
        const uint64_t vb_mc = Traits::alloc_vb(d, vcount * 32u, &vb);
        for (uint32_t i = 0; i < vcount; ++i) {
            const auto& v = verts[done * 3u + i];
            vb[i * 8u + 0u] = abi::cpu_to_le32(f2u(static_cast<float>(v.x)));
            vb[i * 8u + 1u] = abi::cpu_to_le32(f2u(static_cast<float>(v.y)));
            vb[i * 8u + 2u] = abi::cpu_to_le32(f2u(static_cast<float>(v.z) / 65535.0f));
            vb[i * 8u + 3u] = abi::cpu_to_le32(f2u((v.q != 0) ? (static_cast<float>(v.q) * inv_uv) : 1.0f));
            vb[i * 8u + 4u] = abi::cpu_to_le32(v.rgb);
            vb[i * 8u + 5u] = 0u;
            vb[i * 8u + 6u] = abi::cpu_to_le32(f2u(static_cast<float>(v.u) * inv_uv));
            vb[i * 8u + 7u] = abi::cpu_to_le32(f2u(static_cast<float>(v.v) * inv_uv));
        }
        if (!Traits::ring_wait_space(d, Traits::kRingWaitDwords)) return false;
        Traits::emit_3d_state(d, dst_vram_off, pitch_px, z_vram_off, z_write,
                              1u, tex_vram_off, tex_w, tex_h, 0u, 0u, 0u, 0u, vb_mc, vcount * 32u, 32u);
        Traits::emit_draw_tris(d, vcount);
        Traits::post_draw(d);
        done += batch;
    }
    return true;
}

template <class Traits>
bool amd_pm4_draw_dual_tex_tris(FbDev* self, uint32_t dst_vram_off, uint32_t pitch_px,
                                uint32_t z_vram_off, bool z_write,
                                uint32_t tex0_vram_off, uint32_t tex0_w, uint32_t tex0_h,
                                uint32_t tex1_vram_off, uint32_t tex1_w, uint32_t tex1_h,
                                uint32_t tex1_flags,
                                const abi::GpuDualTexVertex3dZ* verts, uint32_t tri_count) {
    auto* d = reinterpret_cast<typename Traits::Dev*>(self);
    if (!d->ring_ready || !verts || tri_count == 0u || pitch_px == 0u) return false;
    if (tex0_w == 0u || tex0_h == 0u || tex1_w == 0u || tex1_h == 0u) return false;
    if (dst_vram_off >= d->base.vram_bytes || tex0_vram_off >= d->base.vram_bytes ||
        tex1_vram_off >= d->base.vram_bytes) return false;
    if (z_vram_off != 0xFFFFFFFFu && z_vram_off >= d->base.vram_bytes) return false;

    const float inv_uv = 1.0f / 65536.0f;
    const uint32_t max_batch = 384u;
    uint32_t done = 0u;
    while (done < tri_count) {
        const uint32_t batch = (tri_count - done > max_batch) ? max_batch : (tri_count - done);
        const uint32_t vcount = batch * 3u;
        Traits::reserve_vb(d, vcount * 40u, 2u);
        volatile uint32_t* vb = nullptr;
        const uint64_t vb_mc = Traits::alloc_vb(d, vcount * 40u, &vb);
        for (uint32_t i = 0; i < vcount; ++i) {
            const auto& v = verts[done * 3u + i];
            vb[i * 10u + 0u] = abi::cpu_to_le32(f2u(static_cast<float>(v.x)));
            vb[i * 10u + 1u] = abi::cpu_to_le32(f2u(static_cast<float>(v.y)));
            vb[i * 10u + 2u] = abi::cpu_to_le32(f2u(static_cast<float>(v.z) / 65535.0f));
            vb[i * 10u + 3u] = abi::cpu_to_le32(f2u((v.q != 0) ? (static_cast<float>(v.q) * inv_uv) : 1.0f));
            vb[i * 10u + 4u] = abi::cpu_to_le32(v.rgb);
            vb[i * 10u + 5u] = 0u;
            vb[i * 10u + 6u] = abi::cpu_to_le32(f2u(static_cast<float>(v.u0) * inv_uv));
            vb[i * 10u + 7u] = abi::cpu_to_le32(f2u(static_cast<float>(v.v0) * inv_uv));
            vb[i * 10u + 8u] = abi::cpu_to_le32(f2u(static_cast<float>(v.u1) * inv_uv));
            vb[i * 10u + 9u] = abi::cpu_to_le32(f2u(static_cast<float>(v.v1) * inv_uv));
        }
        if (!Traits::ring_wait_space(d, Traits::kRingWaitDwords)) return false;
        Traits::emit_3d_state(d, dst_vram_off, pitch_px, z_vram_off, z_write,
                              2u, tex0_vram_off, tex0_w, tex0_h,
                              tex1_vram_off, tex1_w, tex1_h, tex1_flags, vb_mc, vcount * 40u, 40u);
        Traits::emit_draw_tris(d, vcount);
        Traits::post_draw(d);
        done += batch;
    }
    return true;
}

template <class Traits>
bool amd_pm4_draw_tex_tris_f(FbDev* self, uint32_t dst_vram_off, uint32_t pitch_px,
                             uint32_t z_vram_off, bool z_write,
                             uint32_t tex_vram_off, uint32_t tex_w, uint32_t tex_h,
                             const abi::GpuWarpVtx1F* verts, uint32_t tri_count) {
    auto* d = reinterpret_cast<typename Traits::Dev*>(self);
    if (!d->ring_ready || !verts || tri_count == 0u || pitch_px == 0u || tex_w == 0u || tex_h == 0u) return false;
    if (dst_vram_off >= d->base.vram_bytes || tex_vram_off >= d->base.vram_bytes) return false;
    if (z_vram_off != 0xFFFFFFFFu && z_vram_off >= d->base.vram_bytes) return false;

    const uint32_t max_batch = 512u;
    uint32_t done = 0u;
    while (done < tri_count) {
        const uint32_t batch = (tri_count - done > max_batch) ? max_batch : (tri_count - done);
        const uint32_t vcount = batch * 3u;
        const uint32_t total_dw = vcount * 8u;
        Traits::reserve_vb(d, total_dw * 4u, 1u);
        volatile uint32_t* vb = nullptr;
        const uint64_t vb_mc = Traits::alloc_vb(d, total_dw * 4u, &vb);
        const auto* src = reinterpret_cast<const uint32_t*>(verts + done * 3u);
        Traits::copy_vb_dwords(vb, src, total_dw);

        if (!Traits::ring_wait_space(d, Traits::kRingWaitDwords)) return false;
        Traits::emit_3d_state(d, dst_vram_off, pitch_px, z_vram_off, z_write,
                              1u, tex_vram_off, tex_w, tex_h, 0u, 0u, 0u, 0u, vb_mc, total_dw * 4u, 32u);
        Traits::emit_draw_tris(d, vcount);
        Traits::post_draw(d);
        done += batch;
    }
    return true;
}

template <class Traits>
bool amd_pm4_draw_dual_tex_tris_f(FbDev* self, uint32_t dst_vram_off, uint32_t pitch_px,
                                  uint32_t z_vram_off, bool z_write,
                                  uint32_t tex0_vram_off, uint32_t tex0_w, uint32_t tex0_h,
                                  uint32_t tex1_vram_off, uint32_t tex1_w, uint32_t tex1_h,
                                  uint32_t tex1_flags,
                                  const abi::GpuWarpVtx2F* verts, uint32_t tri_count) {
    auto* d = reinterpret_cast<typename Traits::Dev*>(self);
    if (!d->ring_ready || !verts || tri_count == 0u || pitch_px == 0u) return false;
    if (tex0_w == 0u || tex0_h == 0u || tex1_w == 0u || tex1_h == 0u) return false;
    if (dst_vram_off >= d->base.vram_bytes || tex0_vram_off >= d->base.vram_bytes ||
        tex1_vram_off >= d->base.vram_bytes) return false;
    if (z_vram_off != 0xFFFFFFFFu && z_vram_off >= d->base.vram_bytes) return false;

    const uint32_t max_batch = 384u;
    uint32_t done = 0u;
    while (done < tri_count) {
        const uint32_t batch = (tri_count - done > max_batch) ? max_batch : (tri_count - done);
        const uint32_t vcount = batch * 3u;
        const uint32_t total_dw = vcount * 10u;
        Traits::reserve_vb(d, total_dw * 4u, 2u);
        volatile uint32_t* vb = nullptr;
        const uint64_t vb_mc = Traits::alloc_vb(d, total_dw * 4u, &vb);
        const auto* src = reinterpret_cast<const uint32_t*>(verts + done * 3u);
        Traits::copy_vb_dwords(vb, src, total_dw);

        if (!Traits::ring_wait_space(d, Traits::kRingWaitDwords)) return false;
        Traits::emit_3d_state(d, dst_vram_off, pitch_px, z_vram_off, z_write,
                              2u, tex0_vram_off, tex0_w, tex0_h,
                              tex1_vram_off, tex1_w, tex1_h, tex1_flags, vb_mc, total_dw * 4u, 40u);
        Traits::emit_draw_tris(d, vcount);
        Traits::post_draw(d);
        done += batch;
    }
    return true;
}

template <class Traits>
inline void amd_pm4_bind_draw_hooks(FbDev& base) {
    base.hw_draw_gouraud_tri     = amd_pm4_draw_gouraud_tri<Traits>;
    base.hw_draw_tex_tri         = amd_pm4_draw_tex_tri<Traits>;
    base.hw_draw_tex_tris        = amd_pm4_draw_tex_tris<Traits>;
    base.hw_draw_dual_tex_tris   = amd_pm4_draw_dual_tex_tris<Traits>;
    base.hw_draw_tex_tris_f      = amd_pm4_draw_tex_tris_f<Traits>;
    base.hw_draw_dual_tex_tris_f = amd_pm4_draw_dual_tex_tris_f<Traits>;
}

} // namespace fb::amd_common
