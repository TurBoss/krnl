// Adreno 7xx 2D engine: surface clears and buffer copies
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include <stdint.h>

#include "drivers/qcom-adreno/chip.h"
#include "drivers/qcom-adreno/pm4.h"
#include "drivers/qcom-adreno/rt.h"

namespace fb::adreno::blit {

constexpr uint32_t kMaxWidth = 0x4000; // A2D coordinates and source sizes: 14 bit
constexpr uint32_t kAspectDepth = 1u << 0, kAspectStencil = 1u << 1;

struct Rect {
    uint32_t x = 0, y = 0, w = 0, h = 0;
};

// Flushes and invalidates the colour and depth caches and selects the 2D mode with the sysmem cache split
void begin(pm4::Writer& o, const ChipInfo& chip);
// Writes the colour and depth caches back, for the following passes and the CPU
void end(pm4::Writer& o);

// Clears rect of every layer of s. value: the colour (float bits for normalized and float formats, integers for
// integer ones), or depth (float bits) in [0] and stencil in [1]; aspects selects depth and stencil of Z24S8.
// channels: RGBA write mask of colour formats; besides all of the format's channels only RGB or A alone, kept
// through blending (as freedreno keeps the planes of Z24S8), and none of integer formats.
bool clear(pm4::Writer& o, const rt::Surface& s, const Rect& r, const uint32_t value[4], uint32_t aspects,
           uint32_t channels = 0xf);
// The channels of format f a clear with write mask channels changes, or false when clear() cannot keep the others
bool clear_channels(abi::PipeFmt f, uint32_t channels, uint32_t& written);

// Scaled copy of the [x0, x1) x [y0, y1) edges of src into those of dst (a reversed pair mirrors that axis),
// layer by layer (both surfaces give the same layer count), clipped to scissor when given; mask: RGBA writes.
// Multisampled sources resolve into single sampled destinations by averaging, except integer formats.
// Colour formats, and Z16 / Z32F / Z24S8 between equal formats (Z24S8: depth in RGB, stencil in A of mask);
// S8 to and from the stencil of Z24S8 (mask 0x8 into Z24S8).
struct Blit {
    int32_t dst[4] = {}, src[4] = {};
    bool linear = false;
    uint32_t mask = 0xf;
    const Rect* scissor = nullptr;
};
bool blit(pm4::Writer& o, const rt::Surface& dst, const rt::Surface& src, const Blit& b);

// Copies bytes between GPU addresses (non-overlapping)
bool copy(pm4::Writer& o, uint64_t dst, uint64_t src, uint64_t bytes);

} // namespace fb::adreno::blit
