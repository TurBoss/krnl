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
    uint32_t levels = 1, layers = 1, samples = 1;
    SurfLevel level[kMaxLevels];
    uint64_t bytes = 0;
    uint32_t align = 256; // of the base
    // multisampled colour: FMASK and CMASK after the samples (ms_meta)
    uint32_t fmask_off = 0, fmask_tile_max = 0, cmask_off = 0, cmask_block_max = 0, cmask_bytes = 0;
    uint32_t fmask_slice = 0; // bytes from the FMASK of one layer to the next; CMASK: cmask_bytes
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

// Samples of a pixel lie together: a multisampled surface takes the alignment of elements of all its samples
// (UNVERIFIED in AMD documents: libdrm radeon_surface.c:337-385, Linux r600_cs.c:258)
// Levels > 0 have power of two sizes (CB_COLOR*_SIZE: "pitch, height and Z-depth must be powers of 2 for mipmap
// chains"); level 1 starts at the base alignment, the others follow without gaps (Linux r600_cs.c:1411). A 2D tiled
// level narrower or lower than a macro tile and all after it are 1D tiled, as the texture unit takes them (libdrm
// radeon_surface.c:179 surf_minify; UNVERIFIED in AMD documents).
// volume: layers are the slices of a 3D texture, which halve with each level (rounded up to powers of two after level 0)
inline bool surf_layout(Surf& s, uint32_t width, uint32_t height, reg::ArrayMode mode, const Tiling& t,
                        bool volume = false) {
    if (!s.levels || s.levels > kMaxLevels || !width || !height || !s.layers || !s.samples) return false;
    // multisampled surfaces are 2D tiled only (UNVERIFIED: libdrm radeon_surface.c:411)
    if (s.samples > 1 && (s.levels != 1 || volume || mode != reg::k2dTiledThin1)) return false;
    const uint32_t ebpe = s.bpe * s.samples;
    uint32_t pa, ha, base;
    mode_align(mode, ebpe, t, pa, ha, base);
    s.align = base;
    uint64_t at = 0;
    for (uint32_t i = 0; i < s.levels; ++i) {
        uint32_t w = width >> i > 1 ? width >> i : 1, h = height >> i > 1 ? height >> i : 1;
        if (i) w = pow2_ceil(w), h = pow2_ceil(h);
        const uint32_t bw = (w + s.block - 1) / s.block, bh = (h + s.block - 1) / s.block;
        if (mode == reg::k2dTiledThin1 && s.samples == 1 && (bw < pa || bh < ha)) {
            uint32_t unused;
            mode = reg::k1dTiledThin1;
            mode_align(mode, ebpe, t, pa, ha, unused);
        }
        SurfLevel& l = s.level[i];
        l.mode = mode;
        l.pitch = round_up(bw, pa);
        l.height = round_up(bh, ha);
        const uint64_t slice = uint64_t{l.pitch} * l.height * ebpe;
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

// FMASK and CMASK of a multisampled colour surface of width (its pitch) x height pixels, placed after its samples.
// FMASK: 8x8 tiles 2D tiled like a surface of 1 (8 samples: 4) byte elements, twice that against corruption on
// R6xx/R7xx, pitch a multiple of 128 (UNVERIFIED: Mesa r600_texture.c:642-702, libdrm radeon_surface.c:375).
// CMASK: 4 bits per 8x8 tile in macro tiles of sqrt(pipes * 16K) pixels rounded up (width) and down (height) to
// powers of two (R6xx_3D_Registers CB_COLOR*_MASK); slices at pipes * group bytes (UNVERIFIED: Mesa r600_texture.c:716).
// Each layer has masks of its own, the FMASKs of all layers first
inline bool ms_meta(Surf& s, uint32_t width, uint32_t height, const Tiling& t) {
    if (s.samples < 2) return true;
    const uint32_t fbpe = (s.samples <= 4 ? 1u : 4u) * 2u;
    uint32_t pa, ha, fbase;
    mode_align(reg::k2dTiledThin1, fbpe, t, pa, ha, fbase);
    if (pa < 128) pa = 128;
    const uint64_t fp = round_up(width, pa), fh = round_up(height, ha);
    uint32_t mtw = 1;
    while (uint64_t{mtw} * mtw < 16384ull * t.pipes) mtw <<= 1;
    const uint32_t mth = 16384u * t.pipes / mtw, calign = t.pipes * t.group_bytes;
    const uint64_t cp = round_up(width, mtw), ch = round_up(height, mth);
    const uint64_t cbytes = (cp * ch / 128 + calign - 1) / calign * calign;
    if (cp * ch / 16384 > 4096 || fp * fh / 64 > (1u << 20)) return false;
    const uint64_t fslice = (fp * fh * fbpe + fbase - 1) / fbase * fbase;
    uint64_t at = (s.bytes + fbase - 1) / fbase * fbase;
    s.fmask_off = static_cast<uint32_t>(at), s.fmask_tile_max = static_cast<uint32_t>(fp * fh / 64 - 1);
    s.fmask_slice = static_cast<uint32_t>(fslice);
    at = (at + fslice * s.layers + calign - 1) / calign * calign;
    s.cmask_off = static_cast<uint32_t>(at), s.cmask_block_max = static_cast<uint32_t>(cp * ch / 16384 - 1);
    s.cmask_bytes = static_cast<uint32_t>(cbytes);
    at += cbytes * s.layers;
    if (at > 0xffffffffu) return false;
    const uint32_t align = s.align > fbase ? s.align : fbase;
    s.align = align > calign ? align : calign;
    s.bytes = (at + s.align - 1) / s.align * s.align;
    return true;
}

} // namespace fb::r600
