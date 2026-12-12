// GPU blend, depth-stencil, rasterizer, and sampler state descriptors
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/util/format.h"
#include <stdint.h>

namespace gpu::core {

enum class CompareOp : uint8_t {
    kNever    = 0,
    kLess     = 1,
    kEqual    = 2,
    kLessEq   = 3,
    kGreater  = 4,
    kNotEq    = 5,
    kGreatEq  = 6,
    kAlways   = 7,
};

enum class CullMode : uint8_t {
    kNone  = 0,
    kFront = 1,
    kBack  = 2,
};

enum class BlendFactor : uint8_t {
    kZero             = 0,
    kOne              = 1,
    kSrcAlpha         = 2,
    kOneMinusSrcAlpha = 3,
    kDstAlpha         = 4,
    kOneMinusDstAlpha = 5,
};

enum class PrimitiveTopology : uint8_t {
    kPoints        = 0,
    kLines         = 1,
    kLineStrip     = 3,
    kTriangles     = 4,
    kTriangleStrip = 5,
    kTriangleFan   = 6,
};

enum class TexWrap : uint8_t {
    kRepeat      = 0,
    kClampToEdge = 2,
};

enum class TexFilter : uint8_t {
    kNearest = 0,
    kLinear  = 1,
};

struct BlendState {
    bool        enable     = false;
    BlendFactor src_rgb    = BlendFactor::kOne;
    BlendFactor dst_rgb    = BlendFactor::kZero;
    BlendFactor src_alpha  = BlendFactor::kOne;
    BlendFactor dst_alpha  = BlendFactor::kZero;
    uint8_t     color_mask = 0x0Fu; // RGBA bitmask
};

struct RasterState {
    CullMode cull          = CullMode::kNone;
    bool     front_ccw     = true;
    bool     depth_clip    = true;
    bool     clip_half_z   = true; // [0, 1] NDC depth (matches Vulkan, D3D, Matrox, VirGL)
    bool     scissor_en    = false;
};

struct DepthStencilState {
    bool      depth_test  = false;
    bool      depth_write = false;
    CompareOp depth_func  = CompareOp::kLess;
};

struct SamplerState {
    TexWrap   wrap_s     = TexWrap::kRepeat;
    TexWrap   wrap_t     = TexWrap::kRepeat;
    TexFilter min_filter = TexFilter::kNearest;
    TexFilter mag_filter = TexFilter::kNearest;
};

struct ViewportState {
    float x = 0.0f, y = 0.0f, width = 640.0f, height = 480.0f;
    float min_depth = 0.0f, max_depth = 1.0f;
};

struct VertexAttrib {
    uint8_t     location = 0u;
    uint8_t     binding  = 0u;
    uint16_t    offset   = 0u;
    PixelFormat format   = PixelFormat::kR32G32B32A32Float;
};

constexpr size_t kMaxVertexAttribs = 8;

struct VertexLayout {
    uint32_t     stride = 0u;
    uint8_t      attrib_count = 0u;
    VertexAttrib attribs[kMaxVertexAttribs]{};
};

// Fixed-function shading key used by GL 1.x / Tier-1..3 lowering.
struct FixedFuncKey {
    bool has_color    = true;
    bool has_tex0     = false;
    bool modulate_tex = true;
    bool perspective  = true;
};

// Dirty bitmask for lazy GL state validation (Vulkan pre-bakes PipelineDesc directly).
constexpr uint32_t kDirtyBlend      = 1u << 0;
constexpr uint32_t kDirtyRaster     = 1u << 1;
constexpr uint32_t kDirtyDepth      = 1u << 2;
constexpr uint32_t kDirtyViewport   = 1u << 3;
constexpr uint32_t kDirtyVertex     = 1u << 4;
constexpr uint32_t kDirtyShaders    = 1u << 5;
constexpr uint32_t kDirtySampler    = 1u << 6;
constexpr uint32_t kDirtyFb         = 1u << 7;
constexpr uint32_t kDirtyAll        = 0xFFu;

// Canonical immutable pipeline state bundle shared by OpenGL, Vulkan, and all drivers.
struct PipelineDesc {
    BlendState        blend{};
    RasterState       raster{};
    DepthStencilState depth{};
    VertexLayout      vertex{};
    PrimitiveTopology topology = PrimitiveTopology::kTriangles;
    uint32_t          vs_handle = 0u;
    uint32_t          fs_handle = 0u;
};

} // namespace gpu::core
