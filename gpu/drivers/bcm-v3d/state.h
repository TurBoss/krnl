// Broadcom V3D fixed-function draw state in the binning list
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/pipe.h"
#include "drivers/bcm-v3d/batch.h"

namespace fb::v3d {

struct DrawBounds {
    uint32_t x0 = 0, y0 = 0, x1 = 0, y1 = 0; // clip window, [x0, x1)
};

// The packets of rasterization, depth/stencil, blending and viewport for draws of st into batch b. depth_writes:
// the fragment shader writes Z or discards (no early Z). False: the state has no V3D equivalent.
bool state_supported(uint32_t ver, const gpu::pipe::State& st);
bool emit_state(ClStream& cl, uint32_t ver, const gpu::pipe::State& st, const Batch& b, bool points_or_lines,
                bool late_z, DrawBounds& bounds);
// Viewport depth scale and offset (out) from clip to window z
float viewport_z(const gpu::pipe::State& st, float& offset);
// V3D primitive of a pipe primitive; false for those that need conversion first
bool prim_of(abi::PipePrim p, uint32_t& out);

} // namespace fb::v3d
