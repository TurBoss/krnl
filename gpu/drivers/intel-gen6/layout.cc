// Intel Gen6 to Gen7.5 surface layouts: 2D mip levels, array slices, 3D textures and the layers of tiled targets
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// isl.c ISL_DIM_LAYOUT_GFX4_2D and GFX4_3D with HALIGN_4 / VALIGN_4, which count pixels, also for block formats.
// The hardware derives the distance of array slices itself: ARYSPC_LOD0 without further levels, ARYSPC_FULL otherwise.
// Sandy Bridge aligns textures of other formats to 2 rows and always has ARYSPC_FULL, with less padding.

#include "drivers/intel-common/render.h"

namespace fb::gen6 {

namespace {

namespace P = gpu::pipe;

constexpr uint32_t kAlign = 4, kStencilAlign = 8;

uint32_t align(uint32_t v, uint32_t a) { return (v + a - 1) / a * a; }
uint32_t block(const P::Texture& t) { return P::fmt_info(t.fmt).compressed ? 4 : 1; }
uint32_t aw(const P::Texture& t, uint32_t l) { return align(minify(t.width, l), kAlign); }
uint32_t ah(const P::Texture& t, uint32_t l, uint32_t v) { return align(minify(t.height, l), v); }
uint32_t valign(const Device& d, const P::Texture& t) { return d.snb() && !P::fmt_info(t.fmt).compressed ? 2 : kAlign; }
bool is_3d(const P::Texture& t) { return t.target == abi::PipeTexTarget::k3D; }

// Array pitch with room for two levels and padding (ISL_ARRAY_PITCH_SPAN_FULL)
uint32_t full_rows(const Device& d, uint32_t height, uint32_t a) {
    return align(height, a) + align(minify(height, 1), a) + (d.snb() ? 11 : 12) * a;
}

// Level l of a 3D texture has 2^l slices beside each other
uint32_t slice_rows(const P::Texture& t, uint32_t l) { return (minify(t.depth, l) + (1u << l) - 1) >> l; }

} // namespace

TexLayout tex_layout(const Device& d, const P::Texture& t) {
    TexLayout y;
    const uint32_t v = valign(d, t);
    const uint32_t bw = block(t), bytes = P::fmt_info(t.fmt).bytes;
    uint32_t w = 0, h = 0; // pixels of one slice, or of the whole 3D texture
    if (is_3d(t)) {
        for (uint32_t l = 0; l < t.levels; ++l) {
            const uint32_t n = minify(t.depth, l), across = n < 1u << l ? n : 1u << l;
            w = aw(t, l) * across > w ? aw(t, l) * across : w;
            h += ah(t, l, v) * slice_rows(t, l);
        }
        y.qpitch = ah(t, 0, v) / bw;
    } else {
        w = aw(t, 0), h = ah(t, 0, v);
        if (t.levels > 1) {
            const uint32_t below = aw(t, 1) + (t.levels > 2 ? aw(t, 2) : 0);
            uint32_t right = 0;
            for (uint32_t l = 2; l < t.levels; ++l) right += ah(t, l, v);
            w = below > w ? below : w;
            h += right > ah(t, 1, v) ? right : ah(t, 1, v);
        }
        y.mip_rows = t.levels > 1 || d.snb();
        y.qpitch = (y.mip_rows ? full_rows(d, t.height, v) : ah(t, 0, v)) / bw;
    }
    y.valign = static_cast<uint8_t>(v);
    y.pitch = align(w / bw * bytes, 64);
    y.bytes = uint64_t{y.pitch} * (uint64_t{y.qpitch} * (layer_count(t) - 1) + h / bw);
    return y;
}

TexImage tex_image(const Device&, const P::Texture& t, const TexLayout& y, uint32_t level, uint32_t slice) {
    const uint32_t bw = block(t), bytes = P::fmt_info(t.fmt).bytes;
    uint32_t x = 0, row = 0;
    if (is_3d(t)) {
        for (uint32_t l = 0; l < level; ++l) row += ah(t, l, y.valign) * slice_rows(t, l);
        x = (slice & ((1u << level) - 1)) * aw(t, level), row += (slice >> level) * ah(t, level, y.valign);
        return {uint64_t{row / bw} * y.pitch + uint64_t{x / bw} * bytes, y.pitch};
    }
    for (uint32_t l = 0; l < level; ++l) {
        if (l == 1) x += aw(t, 1);
        else row += ah(t, l, y.valign);
    }
    return {(uint64_t{slice} * y.qpitch + row / bw) * y.pitch + uint64_t{x / bw} * bytes, y.pitch};
}

// HwCaps::native_layout is off
TexLayout native_layout(const Device&, const P::Texture&, ShadowKind, uint32_t) { return {}; }
TexPos native_pos(const Device&, const P::Texture&, const TexLayout&, uint32_t, uint32_t) { return {}; }

uint64_t hiz_size(const Device&, const P::Texture&) { return 0; }
bool hiz_place(const Device&, const P::Texture&, uint32_t, HizSurf&) { return false; }
bool emit_hiz(Device&, Batch&, const HwSurf&, HizOp, const HwSurf*, uint8_t, bool) { return false; }

// Depth and stencil buffers with several layers always have room for a second level.
uint32_t target_rows(const Device& d, ShadowKind kind, uint32_t height) {
    return kind == ShadowKind::kColor && !d.snb() ? align(height, kAlign) : full_rows(d, height, kind == ShadowKind::kStencil ? kStencilAlign : kAlign);
}

// Layers do not start at tile rows, so the surface state selects one.
HwSurf layer_of(HwSurf s, uint32_t layer) {
    s.layer += layer, s.depth = 1;
    return s;
}

} // namespace fb::gen6
