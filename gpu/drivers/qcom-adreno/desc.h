// Adreno 7xx texture, image and buffer descriptors (TEX_MEMOBJ) and samplers (TEX_SAMP)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include <stdint.h>

#include "drivers/qcom-adreno/fmt.h"
#include "drivers/qcom-adreno/layout.h"

namespace fb::adreno::desc {

constexpr uint32_t kDwords = 16; // one 64 byte bindless descriptor

enum class Type : uint8_t { k1d = 0, k2d = 1, kCube = 2, k3d = 3, kBuffer = 4 };

struct View {
    abi::PipeFmt format = abi::PipeFmt::kNone;
    Type type = Type::k2d;
    uint32_t base_level = 0, levels = 1;
    uint32_t base_layer = 0, layers = 1; // cube: six per cube
    fmt::Swiz swiz[4] = {fmt::kX, fmt::kY, fmt::kZ, fmt::kW};
    uint32_t min_lod_clamp = 0; // 8.8 fixed point
    bool z24s8_stencil = false; // the stencil of a Z24S8 surface as uint in X (format: kZ24UnormS8Uint)
};

struct Sampler {
    abi::PipeFilter min = abi::PipeFilter::kNearest, mag = abi::PipeFilter::kNearest;
    bool mip = false, mip_linear = false; // mipmapping off, nearest or linear
    abi::PipeWrap wrap[3] = {abi::PipeWrap::kRepeat, abi::PipeWrap::kRepeat, abi::PipeWrap::kRepeat};
    float lod_bias = 0, min_lod = 0, max_lod = 1000;
    bool compare = false;
    abi::PipeCompare func = abi::PipeCompare::kNever;
    uint32_t max_aniso = 1;
    bool seamless_cube = true, unnormalized = false;
    uint32_t border = 0; // entry of the border colour table
};
constexpr uint32_t kSamplerDwords = 4;

// Image view of a surface at iova with layout l; false if the view does not fit the surface
bool image(uint32_t d[kDwords], const layout::Layout& l, uint64_t iova, const View& v);
// Typed buffer view of bytes at iova
bool buffer(uint32_t d[kDwords], abi::PipeFmt format, uint64_t iova, uint32_t bytes);

// Sampler state; *saturate gets the coordinates the shader has to clamp to [0, 1] (GL_CLAMP), one bit per axis
bool sampler(uint32_t d[kSamplerDwords], const Sampler& s, uint32_t* saturate);

} // namespace fb::adreno::desc
