// NVIDIA Tegra20/30 GR3D draw fallback: draws the rasterizer cannot take as GL wants, processed on the CPU
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/nvidia-tegra/gr3d_draw.h"

namespace fb::tegra::gr3d {

// Polygon modes that differ between the faces, culled or flat-shaded unfilled polygons, line stipple, flat-shaded
// and smooth lines, user clip planes (grate_draw_fallback.c grate_draw_fallback_needed)
bool fallback_needed(const gpu::pipe::State& st, const gpu::pipe::Draw& d);
// The vertex program and the primitive stages on the CPU, the window space vertices drawn with a pass-through program
bool fallback_draw(Gr3d& g, const gpu::pipe::State& st, const gpu::pipe::Draw& d, const char** why);
// The CPU program and pass-through programs of a vertex shader
void fallback_release(ShaderObj& vs);

} // namespace fb::tegra::gr3d
