// Surface layouts of AMD R600/R700: array modes, alignment, mipmap levels
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "regs.h"

namespace fb::r600 {

// GB_TILING_CONFIG as programmed: bytes of a memory group, DRAM banks, tile pipes
struct Tiling {
    uint32_t group_bytes = 256, banks = 4, pipes = 1;
};

constexpr uint32_t kMaxLevels = 14; // 8192 texels and the smallest level

struct SurfLevel {
    uint32_t offset = 0;      // bytes from the base of level 0
    uint32_t pitch = 0;       // elements (blocks) per row, a multiple of 8
    uint32_t height = 0;      // rows of elements, padded
    uint32_t slice_bytes = 0; // of one layer or face
    uint32_t slices = 1;      // layers, faces or 3D slices of the level
    reg::ArrayMode mode = reg::kLinearAligned;
};

struct Surf {
    uint32_t bpe = 4, block = 1; // bytes per element, texels per element side (4 for BC formats)
    uint32_t levels = 1, layers = 1;
    SurfLevel level[kMaxLevels];
    uint64_t bytes = 0;
    uint32_t align = 256; // of the base
};

inline uint32_t pow2_ceil(uint32_t v) {
    uint32_t p = 1;
    while (p < v) p <<= 1;
    return p;
}
inline uint32_t round_up(uint32_t v, uint32_t a) { return (v + a - 1) / a * a; }

// Pitch, height and base alignment of an array mode (R6xx_3D_Registers CB_COLOR*_SIZE; base alignment after Linux
// radeon r600_cs.c:248 r600_get_array_mode_alignment)
inline void mode_align(reg::ArrayMode m, uint32_t bpe, const Tiling& t, uint32_t& pitch, uint32_t& height,
                       uint32_t& base) {
    switch (m) {
    case reg::kLinearGeneral:
        pitch = 8, height = 1, base = 256; // the CB pitch field counts 8 elements, the base 256 bytes
        break;
    case reg::kLinearAligned:
        pitch = t.group_bytes / bpe > 64 ? t.group_bytes / bpe : 64, height = 1, base = t.group_bytes;
        break;
    case reg::k1dTiledThin1:
        pitch = t.group_bytes / (8 * bpe) > 8 ? t.group_bytes / (8 * bpe) : 8, height = 8, base = t.group_bytes;
        break;
    case reg::k2dTiledThin1: {
        const uint32_t p = t.group_bytes * t.banks / (bpe * 8);
        pitch = p > t.banks * 8 ? p : t.banks * 8, height = t.pipes * 8;
        const uint32_t macro = t.banks * t.pipes * 64 * bpe, whole = pitch * height * bpe;
        base = macro > whole ? macro : whole;
        break;
    }
    }
}

// Levels > 0 have power of two sizes (CB_COLOR*_SIZE: "pitch, height and Z-depth must be powers of 2 for mipmap
// chains"); level 1 starts at the base alignment, the others follow without gaps (Linux r600_cs.c:1411). A 2D tiled
// level narrower or lower than a macro tile and all after it are 1D tiled, as the texture unit takes them (libdrm
// radeon_surface.c:179 surf_minify; UNVERIFIED in AMD documents).
// volume: layers are the slices of a 3D texture, which halve with each level (rounded up to powers of two after level 0)
inline bool surf_layout(Surf& s, uint32_t width, uint32_t height, reg::ArrayMode mode, const Tiling& t,
                        bool volume = false) {
    if (!s.levels || s.levels > kMaxLevels || !width || !height || !s.layers) return false;
    uint32_t pa, ha, base;
    mode_align(mode, s.bpe, t, pa, ha, base);
    s.align = base;
    uint64_t at = 0;
    for (uint32_t i = 0; i < s.levels; ++i) {
        uint32_t w = width >> i > 1 ? width >> i : 1, h = height >> i > 1 ? height >> i : 1;
        if (i) w = pow2_ceil(w), h = pow2_ceil(h);
        const uint32_t bw = (w + s.block - 1) / s.block, bh = (h + s.block - 1) / s.block;
        if (mode == reg::k2dTiledThin1 && (bw < pa || bh < ha)) {
            uint32_t unused;
            mode = reg::k1dTiledThin1;
            mode_align(mode, s.bpe, t, pa, ha, unused);
        }
        SurfLevel& l = s.level[i];
        l.mode = mode;
        l.pitch = round_up(bw, pa);
        l.height = round_up(bh, ha);
        const uint64_t slice = uint64_t{l.pitch} * l.height * s.bpe;
        if (slice > 0xffffffffu) return false;
        l.slice_bytes = static_cast<uint32_t>(slice);
        if (i == 1) at = (at + base - 1) / base * base;
        l.offset = static_cast<uint32_t>(at);
        const uint32_t d = s.layers >> i > 1 ? s.layers >> i : 1;
        l.slices = !volume ? s.layers : i ? pow2_ceil(d) : d;
        at += slice * l.slices;
        if (at > 0xffffffffu) return false;
    }
    s.bytes = (at + base - 1) / base * base;
    return true;
}

} // namespace fb::r600
