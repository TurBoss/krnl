// Adreno 7xx fixed function graphics state: rasterizer, viewports, depth/stencil and blending
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include <stdint.h>

#include "core/pipe.h"
#include "drivers/qcom-adreno/pm4.h"
#include "drivers/qcom-adreno/rt.h"

namespace fb::adreno::gfx {

constexpr uint32_t kMaxViewports = 16; // GRAS_CL_VIEWPORT

// What the bound targets are: blending and logic ops depend on the formats, depth and stencil tests on the planes
struct Targets {
    uint32_t width = 0, height = 0, samples = 1;
    abi::PipeFmt color[rt::kMaxColor] = {}; // kNone: unbound
    bool depth = false, stencil = false;
};

// The one polygon mode of both faces; false when they differ and neither face is culled (the draw needs one pass
// per face then)
bool polygon_mode(const gpu::pipe::Raster& rs, abi::PipePolyMode& mode);

// The fixed function state of a draw; polygons: the primitives are polygons (polygon offset and modes apply)
bool emit(pm4::Writer& o, const gpu::pipe::State& st, const Targets& t, bool polygons);

// Guard band of one viewport axis (GRAS_CL_GUARDBAND_CLIP_ADJ): the largest NDC range within the rasterizer's
// [-32768, 32767] window coordinates, as an unsigned float with 3 exponent and 6 mantissa bits
uint32_t guardband(float offset, float scale);

} // namespace fb::adreno::gfx
