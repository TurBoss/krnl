// Apple AGX (G13) pixel formats of textures, render targets and the tile buffer
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

#include "abi/drm.h"
#include "drivers/apple-agx/desc.h"
#include "drivers/apple-agx/isa.h"

namespace fb::apple_agx::fmt {

// Hardware form of an abi::PipeFmt, after Mesa's ail_pixel_format table (src/asahi/layout/formats.c). Packed
// formats are named from the least significant bit in both krnl and Mesa, so the table carries over.
struct Info {
    uint8_t channels = 0;
    desc::TexType type = desc::TexType::kUnorm;
    bool srgb = false;
    desc::Channel swz[4] = {desc::Channel::kR, desc::Channel::kG, desc::Channel::kB, desc::Channel::kA}; // sampling
    desc::Channel pbe_swz[4] = {desc::Channel::kR, desc::Channel::kG, desc::Channel::kB, desc::Channel::kA};
    bool renderable = false;
    isa::MemFmt tib = isa::MemFmt::kI32; // tile buffer format (formats.c "renderable" column)
    uint8_t tib_bytes = 0;               // tile buffer bytes of a sample
    uint8_t tib_align = 0;               // their alignment: bytes of the physical format
    uint8_t bits[4] = {};                // bits of each component in memory, 0 for components it lacks
    uint8_t bytes = 0, block_w = 1, block_h = 1;
    bool depth = false, stencil = false;
    bool z_as_z32f = false; // Z24 kept as Z32F (formats.c:186-187)
    bool block_compressed = false;
};

// False for formats the hardware cannot sample (24-bit RGB, three channel 32-bit, scaled vertex formats)
bool info(abi::PipeFmt f, Info& out);

// Sampling swizzle of a view: the format's swizzle applied after the view's abi::kPipeSwz* selects
void compose(const Info& i, const uint8_t view[4], desc::Channel out[4]);

} // namespace fb::apple_agx::fmt
