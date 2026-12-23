// AMD R600/R700 surface addressing (linear, 1D and 2D tiled) shared by the shader core and CB/DB models
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <string>

namespace emu::r600 {

enum ArrayMode : uint32_t {
    kLinearGeneral = 0,
    kLinearAligned = 1,
    k1DTiledThin1 = 2,
    k2DTiledThin1 = 4,
};

// GB_TILING_CONFIG (RV630 RRG DCP_TILING_CONFIG): PIPE_TILING 3:1, BANK_TILING 5:4, GROUP_SIZE 7:6
struct Tiling {
    uint32_t group = 256, banks = 4, pipes = 1;
};

inline Tiling tiling_config(uint32_t gb)
{
    return {256u << (gb >> 6 & 1), 4u << (gb >> 4 & 1), 1u << (gb >> 1 & 3)};
}

struct Surf {
    uint64_t base = 0;
    uint32_t array_mode = kLinearGeneral;
    uint32_t tile_type = 0; // 0 displayable (color), 1 non-displayable (depth)
    uint32_t pitch = 0; // elements; for BC formats a 4x4 block is one element
    uint32_t height = 0;    // elements
    uint32_t bpe = 0;   // bytes per element
    uint32_t slices = 1;
    Tiling t;
};

// 2D_TILED_THIN1 macro tile in elements: the pitch and height alignment of CB_COLOR*_SIZE
inline void macro_tile(const Surf& s, uint32_t& w, uint32_t& h)
{
    w = std::max(s.t.group * s.t.banks / (8 * s.bpe), 8 * s.t.banks);
    h = 8 * s.t.pipes;
}

// UNVERIFIED: the element order inside an 8x8 micro tile is not public; displayable is row-major, non-displayable Morton order
inline uint32_t micro_index(uint32_t tile_type, uint32_t x, uint32_t y)
{
    if (!tile_type)
        return y * 8 + x;
    uint32_t i = 0;
    for (unsigned b = 0; b < 3; ++b)
        i |= ((x >> b) & 1) << (2 * b) | ((y >> b) & 1) << (2 * b + 1);
    return i;
}

inline uint32_t surf_rows(const Surf& s)
{
    return s.array_mode == k1DTiledThin1 ? (s.height + 7) & ~7u : s.height;
}

inline uint64_t surf_slice_bytes(const Surf& s)
{
    return uint64_t(s.pitch) * surf_rows(s) * s.bpe;
}

// Byte address of element (x, y) in slice; callers validate the surface with surf_check() first
inline uint64_t surf_offset(const Surf& s, uint32_t x, uint32_t y, uint32_t slice)
{
    if (s.array_mode == k1DTiledThin1) {
        uint64_t tile = uint64_t(y / 8) * (s.pitch / 8) + x / 8;
        return s.base + slice * surf_slice_bytes(s) + (tile * 64 + micro_index(s.tile_type, x % 8, y % 8)) * s.bpe;
    }
    if (s.array_mode == k2DTiledThin1) {
        // UNVERIFIED: the bank and pipe interleave is not public; the CPU never addresses tiled memory, so this is a
        // bijective stand-in: macro tiles in rows, their micro tiles rotated per macro tile
        uint32_t mw, mh;
        macro_tile(s, mw, mh);
        const uint32_t tw = mw / 8, n = tw * (mh / 8);
        const uint32_t mx = x / mw, my = y / mh;
        const uint32_t t = ((y % mh / 8) * tw + x % mw / 8) ^ ((mx * 3 + my * 5) & (n - 1));
        const uint64_t macro = uint64_t(my) * (s.pitch / mw) + mx;
        return s.base + slice * surf_slice_bytes(s) + ((macro * n + t) * 64 + micro_index(s.tile_type, x % 8, y % 8)) * s.bpe;
    }
    return s.base + ((uint64_t(slice) * s.height + y) * s.pitch + x) * s.bpe;
}

// Pitch/height/base rules of R6xx_3D_Registers CB_COLOR*_SIZE, DB_DEPTH_SIZE and the texture resource
inline bool surf_check(const Surf& s, std::string& why)
{
    const uint32_t group_bytes = s.t.group;
    if (!s.bpe || !s.pitch || !s.height || !s.slices) {
        why = "surface with zero pitch, height, slices or element size";
        return false;
    }
    if (s.height > 8192) {
        why = "surface height " + std::to_string(s.height) + " exceeds 8192";
        return false;
    }
    switch (s.array_mode) {
    case kLinearGeneral:
        return true;
    case kLinearAligned:
        if (s.pitch % 64 || (uint64_t(s.pitch) * s.bpe) % group_bytes) {
            why = "ARRAY_LINEAR_ALIGNED pitch " + std::to_string(s.pitch) +
                " must be a multiple of 64 and pitch*bpe a multiple of " + std::to_string(group_bytes);
            return false;
        }
        break;
    case k1DTiledThin1:
        if (s.pitch % 8 || (uint64_t(s.pitch) * 8 * s.bpe) % group_bytes) {
            why = "ARRAY_1D_TILED_THIN1 pitch " + std::to_string(s.pitch) +
                " must be a multiple of 8 and pitch*8*bpe a multiple of " + std::to_string(group_bytes);
            return false;
        }
        if (s.height % 8) {
            why = "ARRAY_1D_TILED_THIN1 height " + std::to_string(s.height) + " must be a multiple of 8";
            return false;
        }
        break;
    case k2DTiledThin1:
        if ((uint64_t(s.pitch) * 8 * s.bpe / s.t.banks) % group_bytes || s.pitch % (8 * s.t.banks) ||
            uint64_t(s.pitch) * 8 * s.bpe % s.t.banks) {
            why = "ARRAY_2D_TILED_THIN1 pitch " + std::to_string(s.pitch) + " must be a multiple of " +
                std::to_string(8 * s.t.banks) + " and pitch*8*bpe/banks a multiple of " + std::to_string(group_bytes);
            return false;
        }
        if (s.height % (8 * s.t.pipes)) {
            why = "ARRAY_2D_TILED_THIN1 height " + std::to_string(s.height) + " must be a multiple of " +
                std::to_string(8 * s.t.pipes);
            return false;
        }
        // CB_COLOR*_BASE: aligned to group * banks * pipes; lower bits select a bank/pipe swizzle
        if (s.base % (uint64_t(group_bytes) * s.t.banks * s.t.pipes)) {
            why = "ARRAY_2D_TILED_THIN1 base bits below group*banks*pipes (" +
                std::to_string(group_bytes * s.t.banks * s.t.pipes) + " bytes): the bank/pipe swizzle is not modelled";
            return false;
        }
        return true;
    default:
        why = "array mode " + std::to_string(s.array_mode) + " is not valid or not modeled";
        return false;
    }
    // UNVERIFIED: linux drivers/gpu/drm/radeon/r600_cs.c:270-281 base alignment of aligned and 1D tiled arrays
    if (s.base % group_bytes) {
        why = "surface base 0x" + [&] {
            char b[24];
            snprintf(b, sizeof(b), "%llx", (unsigned long long)s.base);
            return std::string(b);
        }() + " must be aligned to the " + std::to_string(group_bytes) + " byte group size";
        return false;
    }
    return true;
}

} // namespace emu::r600
