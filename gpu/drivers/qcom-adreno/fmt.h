// Adreno 7xx formats of textures, render targets and vertex fetch
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include <stdint.h>

#include "abi/drm.h"

namespace fb::adreno::fmt {

constexpr uint8_t kFmtNone = 0xff;

// Component order in memory, most significant byte first (a3xx_color_swap); tiled surfaces always use kWzyx
enum class Swap : uint8_t { kWzyx = 0, kWxyz = 1, kZyxw = 2, kXyzw = 3 };
// Texture descriptor swizzle selects (a6xx_tex_swiz)
enum Swiz : uint8_t { kX = 0, kY = 1, kZ = 2, kW = 3, kZero = 4, kOne = 5 };

constexpr uint8_t kTex = 1u << 0, kRt = 1u << 1, kVtx = 1u << 2, kDepth = 1u << 3, kStencil = 1u << 4,
                  kSrgb = 1u << 5, kRg8 = 1u << 6, kAlphaOne = 1u << 7;

struct Info {
    uint8_t tex = kFmtNone; // a6xx_format for sampling and vertex fetch
    uint8_t rt = kFmtNone;  // a6xx_format for render targets
    Swap swap = Swap::kWzyx; // linear surfaces
    uint8_t cpp = 0;         // bytes per block
    uint8_t block_w = 1, block_h = 1;
    uint8_t flags = 0;
    Swiz swiz[4] = {kX, kY, kZ, kW}; // hidden swizzle of the API format
};

// Unknown and unsupported formats return an Info with cpp 0
Info info(abi::PipeFmt f);

// UBWC may compress the format (freedreno ok_ubwc_format for a7xx: no 8 bit UBWC there; SNORM, 32 bit single
// channel and depth formats other than Z24S8 are not compressed)
bool ubwc_ok(abi::PipeFmt f);

// abi::kFmtCap* of the format (render, blend, filter, multisample, texel buffer, vertex, stencil views), as turnip
// derives its format features: blending and filtering for all but integer formats
uint32_t caps(abi::PipeFmt f);

// Pure integer formats: bits per channel (alpha separately) and signedness; bits 0 for all other formats
struct IntInfo {
    uint8_t bits = 0;
    bool sint = false;
    uint8_t alpha_bits = 0;
};
IntInfo int_info(abi::PipeFmt f);

} // namespace fb::adreno::fmt
