// Adreno 7xx surface layout: tiling, UBWC metadata, mip levels and layers
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

// Alignment rules as observed from the blob driver and described in freedreno's fdl6 layout code (a7xx:
// UBWC surfaces may have linear small levels, the linear threshold counts blocks)

#include "drivers/qcom-adreno/layout.h"

namespace fb::adreno::layout {

namespace {

constexpr uint32_t kLinearThreshold = 16;  // levels narrower than this many blocks stay linear
constexpr uint32_t kMetaWidthAlign = 64;   // UBWC flag pitch, in blocks
constexpr uint32_t kMetaHeightAlign = 16;  // UBWC flag rows, single level
constexpr uint32_t kMetaHeightAlignMip = 64;
constexpr uint32_t kMetaPlaneAlign = 4096;
constexpr uint32_t kUbwcLevelAlign = 4096;
constexpr uint32_t kLayerAlign = 4096;
constexpr uint32_t k3dSliceAlign = 4096;
constexpr uint32_t kTiledBaseAlign = 4096;
constexpr uint32_t kLastLevelRowAlign = 4; // 16x4 GMEM blits read past the last level

constexpr bool pow2(uint64_t v) { return v && !(v & (v - 1)); }
constexpr uint64_t align(uint64_t v, uint64_t a) { return (v + a - 1) & ~(a - 1); }
constexpr uint64_t minify(uint64_t v, uint32_t l) { return v >> l ? v >> l : 1; }
constexpr uint32_t div_up(uint32_t v, uint32_t d) { return (v + d - 1) / d; }
constexpr uint32_t log2(uint32_t v) { return 31 - __builtin_clz(v); }
uint32_t next_pow2(uint32_t v) { return v <= 1 ? 1 : 1u << (32 - __builtin_clz(v - 1)); }

} // namespace

bool ubwc_block(uint32_t cpp, uint32_t samples, bool rg8, uint32_t& w, uint32_t& h) {
    if (rg8 && cpp == 2 && samples == 1) return w = 16, h = 8, true;
    // 1 and 2 byte formats with MSAA have their own shapes
    if (cpp <= 2 && samples > 1) {
        switch (samples) {
            case 2: return w = 8, h = 4, true;
            case 4: return w = 4, h = 4, true;
            case 8: return w = 4, h = 2, true;
            default: return w = h = 0, false;
        }
    }
    switch (cpp * samples) {
        case 1:
        case 2:
        case 4: return w = 16, h = 4, true;
        case 8: return w = 8, h = 4, true;
        case 16: return w = 4, h = 4, true;
        case 32: return w = 4, h = 2, true;
        default: return w = h = 0, false;
    }
}

bool compute(const Desc& d, Layout& out) {
    out.levels.clear();
    out.size = out.layer_stride = out.meta_layer_stride = out.min_slice = 0;
    if (!d.width || !d.height || !d.depth || !d.layers || !d.levels || !d.cpp || !pow2(d.samples) || !d.block_w ||
        !d.block_h)
        return false;
    if ((d.is_3d && d.samples > 1) || (!d.is_3d && d.depth > 1) || (d.pitch && d.layers > 1)) return false;
    uint32_t max_dim = d.width > d.height ? d.width : d.height;
    if (d.is_3d && d.depth > max_dim) max_dim = d.depth;
    if (d.levels > log2(max_dim) + 1) return false;

    const uint32_t cpp = d.cpp * d.samples;
    const bool rg8 = d.rg8 && cpp == 2;
    const bool tiled = d.tile == Tile::kTiled && pow2(cpp);
    uint32_t bw = 0, bh = 0;
    bool ubwc = tiled && d.ubwc && !(d.depth > 1 && d.levels > 1) && ubwc_block(d.cpp, d.samples, rg8, bw, bh);
    bool tile_level0 = tiled;
    const uint32_t threshold = kLinearThreshold * d.block_w;
    if (!d.force_ubwc && d.width < threshold) {
        ubwc = false;
        if (!d.depth_stencil) tile_level0 = false; // depth and stencil have no linear layout
    }
    if (d.force_ubwc && !ubwc) return false;
    const bool tile_all = d.depth_stencil || d.force_ubwc;
    out.cpp = cpp, out.ubwc = ubwc, out.layer_first = !d.is_3d;
    out.width = d.width, out.height = d.height, out.depth = d.depth, out.samples = d.samples;
    out.meta_block_w = ubwc ? bw : 0, out.meta_block_h = ubwc ? bh : 0;

    // Three channel formats align their pitch as the matching four channel one
    const uint32_t shift = log2(next_pow2(cpp));
    uint32_t pitch_shift, row_align = 1;
    if (tile_level0) {
        pitch_shift = cpp == 1 || rg8 ? 1 : (shift > 2 ? shift : 2);
        row_align = cpp == 1 || rg8 ? 32 : 16;
        out.base_align = kTiledBaseAlign;
    } else {
        // Imported linear buffers only need 64 byte rows, 16 pixels for wide formats
        pitch_shift = d.pitch && pow2(cpp) ? (cpp > 4 ? shift - 2 : 0) : shift;
        out.base_align = 64;
    }
    const uint32_t pitch_align = 64u << pitch_shift;
    out.pitch_log2 = 6 + pitch_shift, out.tile_all = tile_all && tile_level0;
    const uint64_t pitch0 = d.pitch ? d.pitch : align(uint64_t(div_up(d.width, d.block_w)) * cpp, pitch_align);
    if (pitch0 % pitch_align || pitch0 > 0xffffffffu) return false;

    // UBWC flags: power of two sized with mipmaps, one byte per block
    const bool mips = d.levels > 1;
    const uint32_t meta_rows_align = mips ? kMetaHeightAlignMip : kMetaHeightAlign;
    uint32_t meta_w0 = 0, meta_h0 = 0;
    if (ubwc) {
        meta_w0 = static_cast<uint32_t>(align(div_up(mips ? next_pow2(d.width) : d.width, bw), kMetaWidthAlign));
        meta_h0 = static_cast<uint32_t>(align(div_up(mips ? next_pow2(d.height) : d.height, bh), meta_rows_align));
    }

    if (!out.levels.resize(d.levels)) return false;
    const uint32_t layers_per_level = out.layer_first ? 1 : d.layers;
    uint64_t size = 0, meta_size = 0;
    for (uint32_t l = 0; l < d.levels; ++l) {
        Level& lv = out.levels[l];
        lv = Level{};
        const bool lt = tile_level0 && (tile_all || minify(d.width, l) >= threshold);
        lv.tile = lt ? Tile::kTiled : Tile::kLinear;
        lv.pitch = static_cast<uint32_t>(align(minify(pitch0, l), pitch_align));
        uint32_t rows = div_up(static_cast<uint32_t>(minify(d.height, l)), d.block_h);
        if (lt) rows = static_cast<uint32_t>(align(rows, row_align));
        if (l == d.levels - 1) rows = static_cast<uint32_t>(align(rows, kLastLevelRowAlign));

        lv.offset = d.offset + size;
        const uint64_t bytes = uint64_t(rows) * lv.pitch;
        if (!d.is_3d) {
            lv.size0 = bytes;
        } else if (l == 0) {
            lv.size0 = align(bytes, k3dSliceAlign);
        } else if (out.min_slice) {
            lv.size0 = out.min_slice;
        } else {
            // Slices shrink by four per level until the pitch stops halving, the rows or the 4K alignment need more
            lv.size0 = minify(out.levels[0].size0, 2 * l);
            if (lv.pitch != out.levels[l - 1].pitch / 2) out.min_slice = lv.size0 = bytes;
            if (lv.size0 < bytes) out.min_slice = lv.size0 = bytes;
            if (lv.size0 % k3dSliceAlign) out.min_slice = lv.size0 = align(lv.size0, k3dSliceAlign);
        }
        size += lv.size0 * minify(d.depth, l) * layers_per_level;

        if (ubwc && lt) {
            size = align(size, kUbwcLevelAlign);
            lv.ubwc = true;
            lv.meta_pitch = static_cast<uint32_t>(align(minify(meta_w0, l), kMetaWidthAlign));
            const uint64_t meta_rows = align(minify(meta_h0, l), meta_rows_align);
            lv.meta_size = static_cast<uint32_t>(align(meta_rows * lv.meta_pitch, kMetaPlaneAlign));
            lv.meta_offset = d.offset + meta_size;
            meta_size += lv.meta_size;
        }
    }
    if (out.layer_first) {
        out.layer_stride = align(size, kLayerAlign);
        size = out.layer_stride * d.layers;
    }
    // UBWC flags of all layers and slices go first, as other users of shared buffers expect
    if (ubwc) {
        const uint64_t meta_all = meta_size * d.layers * d.depth;
        out.meta_layer_stride = meta_size;
        for (Level& lv : out.levels) lv.offset += meta_all;
        size += meta_all;
    }
    out.size = size + d.offset;
    return true;
}

bool block_view(const Layout& l, uint32_t level, uint32_t block_w, uint32_t block_h, Layout& out) {
    if (level >= l.levels.size() || !block_w || !block_h || l.ubwc) return false;
    out.levels.clear();
    if (!out.levels.push(l.levels[level])) return false;
    out.size = l.size, out.layer_stride = l.layer_stride, out.meta_layer_stride = 0, out.min_slice = l.min_slice;
    out.base_align = l.base_align, out.samples = l.samples, out.cpp = l.cpp, out.ubwc = false;
    out.layer_first = l.layer_first, out.tile_all = l.tile_all, out.pitch_log2 = l.pitch_log2;
    out.meta_block_w = out.meta_block_h = 0;
    out.width = div_up(uint32_t(minify(l.width, level)), block_w);
    out.height = div_up(uint32_t(minify(l.height, level)), block_h);
    out.depth = uint32_t(minify(l.depth, level));
    return true;
}

} // namespace fb::adreno::layout
