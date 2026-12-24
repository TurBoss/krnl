// Adreno 7xx layouts of gpu-srv textures and surfaces
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include <stdint.h>

#include "core/pipe.h"
#include "drivers/qcom-adreno/desc.h"
#include "drivers/qcom-adreno/layout.h"
#include "drivers/qcom-adreno/rt.h"

namespace fb::adreno::surf {

// What a layout depends on: gpu-srv keeps no driver data with a texture, so every hook derives it again
struct Shape {
    abi::PipeFmt fmt = abi::PipeFmt::kNone;
    abi::PipeTexTarget target = abi::PipeTexTarget::k2D;
    uint32_t width = 0, height = 0, depth = 1, levels = 1, samples = 1;
    uint32_t use = 0; // abi::kTexUse*
};

Shape shape(const gpu::pipe::Texture& t);
Shape shape(const gpu::pipe::Surface& s); // surfaces in the driver layout (pitch 0)
// Both describe the storage: a format view keeps the layout of storage_fmt

// The planes of a texture in one BO: Z32F_S8 keeps its stencil in a second plane (stencil_offset > 0)
struct Planes {
    layout::Layout main, stencil;
    uint64_t stencil_offset = 0;
    uint64_t size = 0;
};

constexpr uint64_t kAlign = 4096;

// False for shapes without a driver layout: gpu-srv keeps those linear
bool planes(const Shape& s, Planes& out);

// A view in format view of planes laid out for format storage (kNone: the same): same tiles and UBWC mode
bool format_view_ok(const Planes& p, abi::PipeFmt storage, abi::PipeFmt view);

// Texture view for the descriptors; false for views the hardware cannot sample
bool view(const gpu::pipe::Texture& t, desc::View& v, bool& stencil_plane);

// Render target of a driver layout surface at the GPU address of its BO; stencil_plane selects the S8 plane
bool target(const gpu::pipe::Surface& s, const Planes& p, uint64_t bo_iova, bool stencil_plane, rt::Surface& out);

} // namespace fb::adreno::surf
