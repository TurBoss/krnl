// Internal GPU driver abstraction interface for 2D/3D hardware
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/caps.h"
#include "core/state.h"
#include <stddef.h>
#include <stdint.h>

namespace gpu::core {

// Opaque handle types for GPU resources managed by any tier backend.
using BufferHandle   = uint32_t;
using TextureHandle  = uint32_t;
using PipelineHandle = uint32_t;
using FenceValue     = uint64_t;

struct DrawDesc {
    uint32_t first_vertex = 0u;
    uint32_t vertex_count = 0u;
    uint32_t instance_count = 1u;
    bool     indexed = false;
};

// Unified lightweight C++20 GPU backend interface (no virtual RTTI overhead required;
// concrete drivers can bind via function table or CRTP/interface).
struct GpuDriverOps {
    GpuCaps caps{};
    void*   ctx = nullptr;

    void (*clear_color)(void* ctx, uint32_t target_id, float r, float g, float b, float a) = nullptr;
    void (*clear_depth)(void* ctx, uint32_t depth_id, float depth) = nullptr;
    bool (*upload_texture)(void* ctx, TextureHandle tex, uint32_t x, uint32_t y,
                           uint32_t w, uint32_t h, const uint32_t* pixels) = nullptr;
    bool (*submit_draw)(void* ctx, const PipelineDesc& pipe, const DrawDesc& draw) = nullptr;
    bool (*present)(void* ctx, uint32_t target_id, bool vsync) = nullptr;
    void (*wait_idle)(void* ctx) = nullptr;
};

} // namespace gpu::core
