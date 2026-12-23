// Broadcom V3D textures in the native layouts: size, CPU access and TMU state
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/pipe.h"
#include "drivers/bcm-v3d/tex.h"
#include "drivers/bcm-v3d/tiling.h"

namespace fb::v3d {

// The layout tiling.h chooses for the texture (UIF and its smaller variants); false: not a V3D texture
bool tex_layout(uint32_t ver, const gpu::pipe::Texture& t, Layout& l);
// Copies between rows of packed texels and a level/layer of the tiled texture at `tiled` (its CPU mapping)
bool tex_copy(const Layout& l, uint8_t* tiled, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w,
              uint32_t h, void* rows, bool to_tex);
// The texture shader state of a binding: base is the GPU address of the texture
bool tex_state(uint32_t ver, const gpu::pipe::Texture& t, const Layout& l, uint32_t base, tex::State& s);
void sampler(uint32_t ver, const gpu::pipe::Sampler& in, const gpu::pipe::Texture& t, tex::Sampler& out);

// ColorSurf/Surface/Texture::tiling of colour BOs in the driver's layout: that of a one-level 2D texture
constexpr uint32_t kColorTiling = 1;
bool color_layout_of(uint32_t ver, abi::PipeFmt fmt, uint32_t width, uint32_t height, Layout& l);

// abi::kFmtCap* of a format (FbDev::pipe_fmt_caps); the same on 4.2 and 7.1
uint32_t fmt_caps(abi::PipeFmt f);

} // namespace fb::v3d
