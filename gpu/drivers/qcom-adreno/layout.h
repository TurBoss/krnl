// Adreno 7xx surface layout: tiling, UBWC metadata, mip levels and layers
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include <stdint.h>

#include "common/vec.h"

namespace fb::adreno::layout {

// TILE_MODE field values of the texture and render target descriptors
enum class Tile : uint8_t { kLinear = 0, kTiled = 3 };

struct Desc {
    uint32_t width = 1, height = 1, depth = 1;
    uint32_t levels = 1, layers = 1, samples = 1;
    uint32_t cpp = 4;                  // bytes per block; three channel formats are linear only
    uint32_t block_w = 1, block_h = 1; // compressed formats
    bool rg8 = false;                  // two 8-bit channels: own tile and UBWC shape
    bool depth_stencil = false;
    bool is_3d = false;
    Tile tile = Tile::kTiled;
    bool ubwc = true;
    bool force_ubwc = false; // shared buffers: keep UBWC also below the linear threshold
    // Imported single layer buffers: given level 0 pitch in bytes and base offset
    uint32_t pitch = 0;
    uint64_t offset = 0;
};

struct Level {
    uint64_t offset = 0; // of layer 0, from the start of the buffer
    uint32_t pitch = 0;  // bytes per block row
    uint64_t size0 = 0;  // bytes of one layer or one 3D slice
    Tile tile = Tile::kLinear;
    bool ubwc = false;        // linear levels of a UBWC surface have no flags
    uint64_t meta_offset = 0; // UBWC flags of layer 0
    uint32_t meta_pitch = 0;  // bytes per flag row, one byte per block
    uint32_t meta_size = 0;
};

struct Layout {
    usr::Vec<Level> levels;
    uint64_t size = 0;
    uint64_t layer_stride = 0; // arrays: whole mip chain per layer; 3D: unused
    uint64_t meta_layer_stride = 0; // per layer and per 3D slice
    uint64_t min_slice = 0; // 3D: the slice size at which levels stop shrinking (TEX_CONST_3 MIN_LAYERSZ), 0: none
    uint32_t base_align = 64;
    uint32_t width = 0, height = 0, depth = 0, samples = 1;
    uint32_t cpp = 0; // including samples
    bool ubwc = false;
    bool layer_first = true;
    bool tile_all = false;    // descriptors: TILE_ALL
    uint32_t pitch_log2 = 6;  // log2 of the pitch alignment in bytes
    uint32_t meta_block_w = 0, meta_block_h = 0;

    uint64_t surface_offset(uint32_t level, uint32_t layer) const {
        const Level& l = levels[level];
        return l.offset + (layer_first ? layer_stride : l.size0) * layer;
    }
    uint64_t meta_offset(uint32_t level, uint32_t layer) const {
        return levels[level].meta_offset + meta_layer_stride * layer;
    }
};

// UBWC flag block in pixels for cpp bytes per pixel and sample; false without UBWC support
bool ubwc_block(uint32_t cpp, uint32_t samples, bool rg8, uint32_t& w, uint32_t& h);

bool compute(const Desc& d, Layout& out);

// One level of l as level 0 of out, in units of block_w x block_h blocks (copies of compressed formats)
bool block_view(const Layout& l, uint32_t level, uint32_t block_w, uint32_t block_h, Layout& out);

} // namespace fb::adreno::layout
