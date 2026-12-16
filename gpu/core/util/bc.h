// BC1 - BC3 (S3TC DXT1/3/5) block codec
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include <stdint.h>

#include "abi/drm.h"

namespace gpu::bc {

// Bytes of a 4x4 block, 0 for formats that are not BC1 - BC3
constexpr uint32_t block_bytes(abi::PipeFmt f) {
    return f == abi::PipeFmt::kBc1Unorm ? 8u : f == abi::PipeFmt::kBc2Unorm || f == abi::PipeFmt::kBc3Unorm ? 16u : 0u;
}

// 16 texels in row order as R, G, B, A bytes
void decode(abi::PipeFmt f, const uint8_t* block, uint8_t rgba[64]);

// punch: BC1 stores alpha below 128 as transparent black, otherwise it ignores alpha
void encode(abi::PipeFmt f, const uint8_t rgba[64], bool punch, uint8_t* block);

} // namespace gpu::bc
