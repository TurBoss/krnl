// Adreno 7xx render targets and the direct (sysmem) render pass
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include <stdint.h>

#include "abi/drm.h"
#include "drivers/qcom-adreno/chip.h"
#include "drivers/qcom-adreno/layout.h"
#include "drivers/qcom-adreno/pm4.h"

namespace fb::adreno::rt {

constexpr uint32_t kMaxColor = 8;     // RB_MRT
constexpr uint32_t kMaxSize = 16384;  // a6xx_reg_xy: 14 bit coordinates
constexpr uint32_t kMaxLayers = 2048; // GRAS_CL_ARRAY_SIZE: 11 bit index

struct Surface {
    const layout::Layout* layout = nullptr; // nullptr: not bound
    uint64_t iova = 0;
    abi::PipeFmt format = {};
    uint32_t level = 0, layer = 0, layers = 1;
};

struct Framebuffer {
    uint32_t width = 0, height = 0, samples = 1;
    Surface color[kMaxColor];
    Surface zs;      // depth, Z24S8 with its stencil, or an S8 stencil-only surface
    Surface stencil; // the separate S8 plane of a Z32F depth surface (Z32F_S8)
};

// Per chip GMEM split of the colour and depth caches in sysmem rendering
struct Ccu {
    uint32_t depth_offset, color_offset;
    uint32_t attr_offset, attr_size; // vertex attribute buffer, a750 family; size 0: none
};
Ccu sysmem_ccu(const ChipInfo& chip);
void emit_ccu(pm4::Writer& o, const ChipInfo& chip);

// Starts a direct render pass into fb; false for framebuffers the hardware cannot render to
bool begin_sysmem(usr::Vec<uint32_t>& ib, const ChipInfo& chip, const Framebuffer& fb);
// Ends it: the colour and depth caches written back for the following passes, the 2D engine and the CPU
void end_sysmem(pm4::Writer& o);

} // namespace fb::adreno::rt
