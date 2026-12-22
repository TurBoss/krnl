// Matrox M9x: 3D state encoding, pipe_caps, pipe_clear, and draw_tris
// Ported from René Rebe's Linux DRM & Mesa M9x drivers (m9_hw_encode.h, m9_triangle.c, m9_draw.c).
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/matrox-m9x/m9x_internal.h"

namespace fb::m9x {

namespace {

uint32_t f2u(float f) {
    uint32_t u = 0;
    __builtin_memcpy(&u, &f, sizeof(u));
    return u;
}

uint32_t encode_wrap(abi::PipeWrap w) {
    switch (w) {
        case abi::PipeWrap::kRepeat:         return 0u;
        case abi::PipeWrap::kClampToEdge:    return 1u;
        case abi::PipeWrap::kMirroredRepeat: return 4u;
        case abi::PipeWrap::kClampToBorder:  return 7u;
        default:                             return 0u;
    }
}

uint32_t encode_blend_ae(const gpu::pipe::State& st) {
    const auto& bl = st.blend[0];
    if (!bl.enable) return 0x22444442u; // Pass-through (src=1, dst=0)
    auto fac = [](abi::PipeBlendFactor b) -> uint32_t {
        switch (b) {
            case abi::PipeBlendFactor::kZero:             return 0u;
            case abi::PipeBlendFactor::kOne:              return 1u;
            case abi::PipeBlendFactor::kSrcColor:         return 2u;
            case abi::PipeBlendFactor::kOneMinusSrcColor: return 3u;
            case abi::PipeBlendFactor::kSrcAlpha:         return 4u;
            case abi::PipeBlendFactor::kOneMinusSrcAlpha: return 5u;
            case abi::PipeBlendFactor::kDstAlpha:         return 6u;
            case abi::PipeBlendFactor::kOneMinusDstAlpha: return 7u;
            case abi::PipeBlendFactor::kDstColor:         return 8u;
            case abi::PipeBlendFactor::kOneMinusDstColor: return 9u;
            default:                                      return 1u;
        }
    };
    return (1u << 0) |
           (fac(bl.src_rgb) << 4) | (fac(bl.dst_rgb) << 8) |
           (fac(bl.src_a) << 12) | (fac(bl.dst_a) << 16);
}

} // namespace

void pipe_caps(FbDev*, abi::PipeCaps& caps) {
    caps.hw_level = static_cast<uint32_t>(abi::PipeLevel::kFixed);
    caps.max_fs_units = 4u;
    caps.max_targets = 1u;
    caps.max_tex_size = 2048u;
}

bool pipe_clear(FbDev* self, gpu::pipe::State& st, const gpu::pipe::Clear& clear) {
    auto* d = reinterpret_cast<M9xDev*>(self);
    if (!d || !d->engine_ok || d->hung) return false;

    const uint32_t x = st.scissor_en ? st.scissor.x : 0u;
    const uint32_t y = st.scissor_en ? st.scissor.y : 0u;
    const uint32_t w = st.scissor_en ? st.scissor.w : st.color[0].width;
    const uint32_t h = st.scissor_en ? st.scissor.h : st.color[0].height;
    if (w == 0u || h == 0u) return true;

    if ((clear.mask & abi::kPipeClearColor) != 0u && st.color[0].valid()) {
        auto cl = [](float v) -> uint32_t {
            if (v <= 0.0f) return 0u;
            if (v >= 1.0f) return 255u;
            return static_cast<uint32_t>(v * 255.0f + 0.5f);
        };
        const uint32_t argb = (cl(clear.color[3]) << 24) | (cl(clear.color[0]) << 16) |
                              (cl(clear.color[1]) << 8) | cl(clear.color[2]);
        if (!hw_fill_area(self, Area{st.color[0].mem.vram, st.color[0].pitch, x, y}, w, h, 4u, argb)) {
            return false;
        }
    }

    if ((clear.mask & (abi::kPipeClearDepth | abi::kPipeClearStencil)) != 0u && st.zs.valid()) {
        const float zd = clear.depth < 0.0f ? 0.0f : (clear.depth > 1.0f ? 1.0f : clear.depth);
        const uint32_t z24 = static_cast<uint32_t>(static_cast<double>(zd) * 16777215.0 + 0.5) & 0xFFFFFFu;
        const uint32_t s8 = static_cast<uint32_t>(clear.stencil & 0xFFu);
        const uint32_t word = (s8 << 24) | z24;
        if (!hw_fill_area(self, Area{st.zs.mem.vram, st.zs.pitch, x, y}, w, h, 4u, word)) {
            return false;
        }
    }
    return true;
}

bool draw_tris(FbDev* self, const gpu::pipe::State& st, const tnl::Batch& batch) {
    auto* d = reinterpret_cast<M9xDev*>(self);
    if (!d || !d->engine_ok || d->hung || batch.verts < 3u || !st.color[0].valid()) return false;

    const uint32_t units = batch.units > 4u ? 4u : batch.units;
    const uint32_t color_span = st.color[0].pitch / 4u;
    const uint32_t depth_span = st.zs.valid() ? (st.zs.pitch / 4u) : 0u;

    const uint32_t sc_x0 = st.scissor_en ? st.scissor.x : 0u;
    const uint32_t sc_y0 = st.scissor_en ? st.scissor.y : 0u;
    const uint32_t sc_x1 = st.scissor_en ? (st.scissor.x + st.scissor.w) : st.color[0].width;
    const uint32_t sc_y1 = st.scissor_en ? (st.scissor.y + st.scissor.h) : st.color[0].height;

    const bool z_en = st.ds.depth_test && st.zs.valid();
    const bool z_wr = z_en && st.ds.depth_write;
    const uint32_t a8 = hw_depth_a8(z_en, z_wr, hw_compare(st.ds.depth_func));
    const uint32_t ef = 0x000000AAu | hw_depth_ef(z_en, z_wr);
    const uint32_t ab = hw_color_mask(st.blend[0].color_mask);
    const uint32_t ae = encode_blend_ae(st);

    if (!cmd_begin(*d)) return false;
    d->state_2d_loaded = false; // 3D draw supersedes 2D state

    // 1. Emit M9x 3D render target, depth, blend, colour mask, and scissor/guardband state.
    const uint32_t state_words[] = {
        hw_hdr2(0xB0, 0xB1),
            static_cast<uint32_t>(st.color[0].mem.vram) | kTagLocal,
            hw_surface_desc0(kFmtA8R8G8B8, 0u, 0u, 0u, color_span),
        hw_hdr2(0xB8, 0xB9),
            st.zs.valid() ? (static_cast<uint32_t>(st.zs.mem.vram) | kTagLocal) : 0u,
            st.zs.valid() ? hw_surface_desc0(kFmtD24S8, 0u, 0u, 0u, depth_span) : 0u,
        hw_hdr3(0xA8, 0xA9, 0xAA), a8, 0u, 0u,
        hw_hdr3(0xAB, 0xAC, 0xAE), ab, 0xFFFFFFFFu, ae,
        hw_hdr3(0xF0, 0xEF, 0xD7), 0x00000000u, ef, 0u,
        hw_hdr(0xF5, 0xF6, 0xC4, 0xC5),
            (sc_y0 << 16) | (sc_x0 & 0xFFFFu),
            (sc_y1 << 16) | (sc_x1 & 0xFFFFu),
            0x40004000u, 0x40004000u,
    };
    for (uint32_t w : state_words) if (!cmd_put(*d, w)) return false;

    // 2. Bind active texture units 0..units-1.
    for (uint32_t u = 0; u < units; ++u) {
        const auto& tb = st.tex[1][u];
        if (!tb.bound() || tb.tex.width == 0u || tb.tex.height == 0u) continue;
        const auto& tex = tb.tex;
        const auto& smp = tb.samp;
        const uint32_t filt = ((smp.min == abi::PipeFilter::kLinear) ? 0x002u : 0u) |
                              ((smp.mag == abi::PipeFilter::kLinear) ? 0x010u : 0u);
        const uint32_t w7c = 0x00009200u | filt |
                             (encode_wrap(smp.wrap[0]) << 22) |
                             (encode_wrap(smp.wrap[1]) << 25);
        const uint32_t tex_words[] = {
            hw_hdr1(0x70u + u), 0x00040018u,
            hw_hdr3(0x78u, 0x79u, 0x7Au),
                static_cast<uint32_t>(tex.mem.vram) | kTagLocal,
                (kFmtA8R8G8B8 << 24) | (tex.width & 0xFFFFu),
                (1u << 16) | (tex.height & 0xFFFFu),
            hw_hdr2(0x7Cu, 0x7Du), w7c, 0u,
        };
        for (uint32_t w : tex_words) if (!cmd_put(*d, w)) return false;
    }

    // 3. Stream screen-space triangle vertices through the M9x primitive packet port (0x60..0x6B).
    for (uint32_t i = 0; i + 2u < batch.verts; i += 3u) {
        // Flush and reopen command buffer if nearing ring capacity.
        if (d->cmd_len + 48u >= kCmdRingBytes / 4u) {
            if (!cmd_submit(*d, true) || !cmd_begin(*d)) return false;
        }
        for (uint32_t k = 0; k < 3u; ++k) {
            const tnl::Vertex& v = batch.vertex(i + k);
            const uint32_t argb = tnl::color_with_spec(v);
            if (!cmd_put(*d, hw_hdr(0x60u, 0x61u, 0x62u, 0x63u)) ||
                !cmd_put(*d, f2u(v.x)) ||
                !cmd_put(*d, f2u(v.y)) ||
                !cmd_put(*d, f2u(v.z)) ||
                !cmd_put(*d, f2u(v.rhw))) return false;
            if (units > 0u) {
                const float* tc = batch.tex(i + k, 0u);
                if (!cmd_put(*d, hw_hdr3(0x64u, 0x65u, 0x66u)) ||
                    !cmd_put(*d, argb) ||
                    !cmd_put(*d, f2u(tc[0])) ||
                    !cmd_put(*d, f2u(tc[1]))) return false;
            } else {
                if (!cmd_put(*d, hw_hdr1(0x64u)) || !cmd_put(*d, argb)) return false;
            }
        }
        // Trigger triangle rasterization.
        if (!cmd_put(*d, hw_hdr1(0x6Cu)) || !cmd_put(*d, 0x00000003u)) return false;
    }

    return cmd_submit(*d, false);
}

} // namespace fb::m9x
