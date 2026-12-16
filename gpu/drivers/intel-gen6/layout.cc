// Intel Gen7 surface layouts: 2D mip levels, array slices, 3D textures and the layers of tiled targets
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// isl.c ISL_DIM_LAYOUT_GFX4_2D and GFX4_3D with HALIGN_4 / VALIGN_4, which count pixels, also for block formats.
// The hardware derives the distance of array slices itself: ARYSPC_LOD0 without further levels, ARYSPC_FULL otherwise.

#include "drivers/intel-common/render.h"

namespace fb::gen6 {

namespace {

namespace P = gpu::pipe;

constexpr uint32_t kAlign = 4, kStencilAlign = 8;

uint32_t align(uint32_t v, uint32_t a) { return (v + a - 1) / a * a; }
uint32_t block(const P::Texture& t) { return P::fmt_info(t.fmt).compressed ? 4 : 1; }
uint32_t aw(const P::Texture& t, uint32_t l) { return align(minify(t.width, l), kAlign); }
uint32_t ah(const P::Texture& t, uint32_t l) { return align(minify(t.height, l), kAlign); }
bool is_3d(const P::Texture& t) { return t.target == abi::PipeTexTarget::k3D; }

// Array pitch with room for two levels and 12 rows of padding (ISL_ARRAY_PITCH_SPAN_FULL)
uint32_t full_rows(uint32_t height, uint32_t a) { return align(height, a) + align(minify(height, 1), a) + 12 * a; }

// Level l of a 3D texture has 2^l slices beside each other
uint32_t slice_rows(const P::Texture& t, uint32_t l) { return (minify(t.depth, l) + (1u << l) - 1) >> l; }

} // namespace

TexLayout tex_layout(const P::Texture& t) {
    TexLayout y;
    const uint32_t bw = block(t), bytes = P::fmt_info(t.fmt).bytes;
    uint32_t w = 0, h = 0; // pixels of one slice, or of the whole 3D texture
    if (is_3d(t)) {
        for (uint32_t l = 0; l < t.levels; ++l) {
            const uint32_t n = minify(t.depth, l), across = n < 1u << l ? n : 1u << l;
            w = aw(t, l) * across > w ? aw(t, l) * across : w;
            h += ah(t, l) * slice_rows(t, l);
        }
        y.qpitch = ah(t, 0) / bw;
    } else {
        w = aw(t, 0), h = ah(t, 0);
        if (t.levels > 1) {
            const uint32_t below = aw(t, 1) + (t.levels > 2 ? aw(t, 2) : 0);
            uint32_t right = 0;
            for (uint32_t l = 2; l < t.levels; ++l) right += ah(t, l);
            w = below > w ? below : w;
            h += right > ah(t, 1) ? right : ah(t, 1);
        }
        y.mip_rows = t.levels > 1;
        y.qpitch = (y.mip_rows ? full_rows(t.height, kAlign) : ah(t, 0)) / bw;
    }
    y.pitch = align(w / bw * bytes, 64);
    y.bytes = uint64_t{y.pitch} * (uint64_t{y.qpitch} * (layer_count(t) - 1) + h / bw);
    return y;
}

TexImage tex_image(const P::Texture& t, const TexLayout& y, uint32_t level, uint32_t slice) {
    const uint32_t bw = block(t), bytes = P::fmt_info(t.fmt).bytes;
    uint32_t x = 0, row = 0;
    if (is_3d(t)) {
        for (uint32_t l = 0; l < level; ++l) row += ah(t, l) * slice_rows(t, l);
        x = (slice & ((1u << level) - 1)) * aw(t, level), row += (slice >> level) * ah(t, level);
        return {uint64_t{row / bw} * y.pitch + uint64_t{x / bw} * bytes, y.pitch};
    }
    for (uint32_t l = 0; l < level; ++l) {
        if (l == 1) x += aw(t, 1);
        else row += ah(t, l);
    }
    return {(uint64_t{slice} * y.qpitch + row / bw) * y.pitch + uint64_t{x / bw} * bytes, y.pitch};
}

// Depth and stencil buffers with several layers always have room for a second level.
uint32_t target_rows(ShadowKind kind, uint32_t height) {
    return kind == ShadowKind::kColor ? align(height, kAlign) : full_rows(height, kind == ShadowKind::kStencil ? kStencilAlign : kAlign);
}

// Layers do not start at tile rows, so the surface state selects one.
HwSurf layer_of(HwSurf s, uint32_t layer) {
    s.layer += layer, s.depth = 1;
    return s;
}

} // namespace fb::gen6
