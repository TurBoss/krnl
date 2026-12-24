// Vivante GC surface layouts: linear, 4x4 tiles, 64x64 supertiles and their split forms for two pixel pipes
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

namespace fb::viv {

// Bit 0: tiles, bit 1: supertiles, bit 2: split between two pixel pipes (Mesa etnaviv_internal.h ETNA_LAYOUT_*)
enum class Tiling : uint8_t { kLinear = 0, kTiled = 1, kSuperTiled = 3, kMultiTiled = 5, kMultiSuperTiled = 7 };
constexpr bool tiled(Tiling t) { return static_cast<uint8_t>(t) & 1u; }
constexpr bool super(Tiling t) { return static_cast<uint8_t>(t) & 2u; }
constexpr bool multi(Tiling t) { return static_cast<uint8_t>(t) & 4u; }

// One image: rows of stride bytes (of a pixel row, as the RS and PE take it), padded to the layout's alignment
struct Surf {
    Tiling tiling = Tiling::kLinear;
    uint32_t cpp = 4;            // bytes of a pixel
    uint32_t width = 0, height = 0;
    uint32_t padded_w = 0, padded_h = 0;
    uint32_t stride = 0;         // padded_w * cpp
    uint64_t size = 0;           // all pipes
    uint64_t pipe_off = 0;       // offset of the second pipe's half, 0 when not split
    uint64_t ts_size = 0;        // tile status bytes, 0: none
};

constexpr uint32_t align_up(uint32_t v, uint32_t a) { return (v + a - 1) / a * a; }

// Padding of Mesa etnaviv_resource.c etna_layout_multiple, single-sampled; rs: the RS reads or writes it
inline void surf_padding(Tiling t, uint32_t pipes, bool rs, uint32_t& px, uint32_t& py) {
    switch (t) {
    case Tiling::kLinear: px = rs ? 16 : 4, py = rs ? 4 : 1; break;
    case Tiling::kTiled: px = rs ? 16 : 4, py = 4; break;
    case Tiling::kSuperTiled: px = 64, py = 64; break;
    case Tiling::kMultiTiled: px = 16, py = 4 * pipes; break;
    case Tiling::kMultiSuperTiled: px = 64, py = 64 * pipes; break;
    }
}

// Tile status: bits_per_tile for each 64 bytes of the image (Mesa etnaviv_resource.c:254-258), rows of 0x100 bytes per pipe
inline uint64_t ts_bytes(uint64_t size, uint32_t bits_per_tile, uint32_t pipes) {
    const uint64_t raw = (size + 64 * 8 / bits_per_tile - 1) / (64 * 8 / bits_per_tile);
    const uint64_t a = 0x100u * pipes;
    return (raw + a - 1) / a * a;
}

inline bool surf_init(Surf& s, Tiling t, uint32_t cpp, uint32_t w, uint32_t h, uint32_t pipes, bool rs) {
    if (!w || !h || !cpp || (multi(t) && pipes < 2)) return false;
    uint32_t px = 1, py = 1;
    surf_padding(t, pipes, rs, px, py);
    s.tiling = t, s.cpp = cpp, s.width = w, s.height = h;
    s.padded_w = align_up(w, px), s.padded_h = align_up(h, py);
    s.stride = s.padded_w * cpp;
    s.size = uint64_t{s.stride} * s.padded_h;
    s.pipe_off = multi(t) ? s.size / 2 : 0;
    s.ts_size = 0;
    return s.padded_w <= 0xffffu && s.stride <= 0x3ffffu / (tiled(t) ? 4 : 1);
}

// Byte offset of pixel (x, y). Supertiles: 8x4 groups of 2x4 tiles of 4x4 pixels, all row-major (Linux
// include/uapi/drm/drm_fourcc.h:865-875). Split layouts: tile rows alternate between the pipes (UNVERIFIED).
inline uint64_t pixel_offset(const Surf& s, uint32_t x, uint32_t y) {
    uint64_t base = 0;
    if (multi(s.tiling)) base = (y >> 2 & 1u) ? s.pipe_off : 0, y = (y >> 3) << 2 | (y & 3u);
    if (!tiled(s.tiling)) return base + uint64_t{y} * s.stride + uint64_t{x} * s.cpp;
    if (!super(s.tiling)) {
        const uint64_t tile = uint64_t{y >> 2} * s.stride * 4 + uint64_t{x >> 2} * 16 * s.cpp;
        return base + tile + ((y & 3u) * 4 + (x & 3u)) * s.cpp;
    }
    const uint64_t st = uint64_t{y >> 6} * s.stride * 64 + uint64_t{x >> 6} * 64 * 64 * s.cpp;
    const uint32_t lx = x & 63u, ly = y & 63u;
    const uint32_t group = (ly >> 4) * 8 + (lx >> 3), tile = (ly >> 2 & 3u) * 2 + (lx >> 2 & 1u);
    return base + st + ((group * 8 + tile) * 16 + (ly & 3u) * 4 + (lx & 3u)) * s.cpp;
}

// Copies pixels of rectangle (x, y, w, h) between the image at img and packed rows (row pitch bytes apart)
inline void surf_copy(const Surf& s, uint8_t* img, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint8_t* rows,
                      uint32_t pitch, bool to_img) {
    for (uint32_t j = 0; j < h; ++j)
        for (uint32_t i = 0; i < w;) {
            // Runs within a 4-pixel tile row are contiguous in every layout
            const uint32_t run = s.tiling == Tiling::kLinear ? w - i : (4 - ((x + i) & 3u)) < w - i ? 4 - ((x + i) & 3u) : w - i;
            uint8_t* p = img + pixel_offset(s, x + i, y + j);
            uint8_t* r = rows + uint64_t{j} * pitch + uint64_t{i} * s.cpp;
            to_img ? __builtin_memcpy(p, r, uint64_t{run} * s.cpp) : __builtin_memcpy(r, p, uint64_t{run} * s.cpp);
            i += run;
        }
}

} // namespace fb::viv
