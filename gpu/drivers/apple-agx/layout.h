// Apple AGX (G13) image layouts: GPU tiling, twiddled and linear miptrees, compression metadata, tile buffer
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "abi/drm.h"

// Rules of Mesa 26.2.7 src/asahi/layout/layout.c (ail), checked against its tables measured on Metal
// (src/asahi/layout/tests/*.txt) by test/run_desc.sh.
namespace fb::apple_agx::layout {

inline constexpr uint32_t kPage = 0x4000, kCacheLine = 0x80;
inline constexpr uint32_t kMaxLevels = 16; // 4-bit level fields of the descriptors

enum class Tiling : uint8_t { kLinear, kTwiddled, kGpu };

struct Desc {
    Tiling tiling = Tiling::kGpu;
    uint32_t width = 1, height = 1, depth = 1; // depth: layers, or the depth of 3D images
    uint32_t levels = 1;                       // more than 1 allocates the full chain
    uint32_t bytes = 4, block_w = 1, block_h = 1;
    uint32_t samples = 1;
    bool compressed = false;   // lossless framebuffer compression
    bool zs = false;           // depth or stencil plane
    bool writeable = false;    // image stores
    bool renderable = false;
    bool mipmapped_z = false;  // 3D images: the chain also halves depth
    uint32_t linear_stride = 0; // bytes, 0: smallest cache-line aligned stride
};

struct Layout {
    Desc d;
    uint32_t levels = 1;
    uint64_t level_offset[kMaxLevels + 1] = {};
    uint32_t tile_w[kMaxLevels] = {}, tile_h[kMaxLevels] = {}; // elements
    uint32_t stride_el[kMaxLevels] = {};
    uint32_t linear_stride = 0;
    uint64_t layer_stride = 0;
    bool page_aligned_layers = false;
    uint32_t mip_tail_first = 0;
    uint64_t metadata_offset = 0, metadata_layer_stride = 0;
    uint64_t metadata_level_offset[kMaxLevels] = {};
    uint64_t size = 0;
};

// False for invalid descriptions (zero sizes, mipmapped linear, more than kMaxLevels levels)
bool make(const Desc& d, Layout& l);

uint32_t el_w(const Layout& l, uint32_t level); // level width in blocks
uint32_t el_h(const Layout& l, uint32_t level);
// Byte offset of block (x, y) within a level of a tiled layout: tiles in rows, Morton order inside a tile
uint64_t tiled_offset(const Layout& l, uint32_t level, uint32_t x_el, uint32_t y_el);
// Byte offset of (x, y) of a layer and level
uint64_t offset(const Layout& l, uint32_t layer, uint32_t level, uint32_t x_el, uint32_t y_el);

// CPU copies of a block rectangle between a linear buffer and an uncompressed level (uploads before the GPU
// copy engine path exists, readback, tests)
void tile(const Layout& l, uint8_t* image, uint32_t layer, uint32_t level, const uint8_t* src, uint32_t src_pitch,
          uint32_t x_el, uint32_t y_el, uint32_t w_el, uint32_t h_el);
void detile(const Layout& l, const uint8_t* image, uint32_t layer, uint32_t level, uint8_t* dst, uint32_t dst_pitch,
            uint32_t x_el, uint32_t y_el, uint32_t w_el, uint32_t h_el);

// Lossless compression is possible for render target formats from 16x16 samples on (layout.h:444)
bool can_compress(uint32_t w, uint32_t h, uint32_t samples);
bool level_compressed(const Layout& l, uint32_t level);

// Tile buffer of a render pass (agx_tilebuffer.c:28): targets sorted by alignment, those over the limits spilled
inline constexpr uint32_t kMaxRts = 8;
struct Tib {
    uint8_t offset[kMaxRts] = {};
    bool spilled[kMaxRts] = {};
    uint32_t sample_bytes = 0;
    uint32_t samples = 1;
    uint32_t tile_px = 32 * 32; // 32x32, 32x16 or 16x16
    uint32_t total() const { return sample_bytes * samples * tile_px; }
};
// fmts[i] kNone: unused target; false for formats that are not render targets
bool tilebuffer(const abi::PipeFmt* fmts, uint32_t n, uint32_t samples, Tib& t);

} // namespace fb::apple_agx::layout
