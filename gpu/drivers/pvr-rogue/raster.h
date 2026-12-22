// PowerVR Rogue BXE-4-32 persistent TA/3D programmable raster runtime
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "abi/ring.h"
#include "core/util/sw_pipe.h"
#include "drivers/pvr-rogue/usc.h"
#include <stdint.h>

namespace pvr::rogue::raster {

enum class DepthFormat : uint8_t {
    kNone = 0,
    kZ32Float = 1,
    kZ24Unorm = 2, // 32-bit word: depth in the low 24 bits
    kZ16Unorm = 3,
};

struct TextureState {
    bool enabled = false;
    uint64_t image_word0 = 0, image_word1 = 0;
    uint64_t sampler_word0 = 0, sampler_word1 = 0;
};

struct ColorTarget {
    uint64_t gpu_va = 0;
    uint32_t pitch = 0; // bytes
    bool bgra = true;
};

struct Target {
    uint64_t gpu_va = 0;
    uint32_t width = 0, height = 0;
    uint32_t pitch = 0; // bytes
    bool bgra = true;   // B8G8R8A8 vs R8G8B8A8 memory byte order
    // Optional MRT targets 1..kMaxColorTargets-1 (num_targets in 1..4).
    ColorTarget extra_targets[usc::kMaxColorTargets - 1u]{};
    uint32_t num_targets = 1u;
    // Hardware scissor / region clip rectangle; clip_w == 0 means full target.
    uint32_t clip_x = 0, clip_y = 0, clip_w = 0, clip_h = 0;
    // Optional depth/stencil buffer (used when depth_test or stencil_test is true).
    uint64_t depth_va = 0;
    uint32_t depth_width = 0, depth_height = 0, depth_pitch = 0;
    DepthFormat depth_fmt = DepthFormat::kNone;
    bool depth_test = false, depth_write = false;
    uint8_t depth_func = 7; // TA_CMPMODE: 0 never .. 7 always
    // Optional ISP depth bias (polygon offset).
    bool depth_bias_en = false;
    float depth_bias_units = 0.0f, depth_bias_factor = 0.0f, depth_bias_clamp = 0.0f;
    // Front and optional two-sided back packed Z24S8 stencil state.
    bool stencil_test = false;
    bool two_sided_stencil = false;
    uint8_t stencil_func = 7, stencil_fail = 0, stencil_zfail = 0, stencil_zpass = 0;
    uint8_t stencil_ref = 0, stencil_mask = 0xff, stencil_wmask = 0xff;
    uint8_t back_stencil_func = 7, back_stencil_fail = 0, back_stencil_zfail = 0, back_stencil_zpass = 0;
    uint8_t back_stencil_ref = 0, back_stencil_mask = 0xff, back_stencil_wmask = 0xff;
    // Optional occlusion query counter index (ISP_VISTEST / ISP_VISBOOL).
    bool vis_test = false, vis_bool = false;
    uint16_t vis_reg = 0;
    // Render-target array layer index for layered rendering (default 0).
    uint16_t rta_layer = 0;
    // MSAA sample count (1, 2, 4, or 8).
    uint8_t samples = 1u;
    // Optional VCE stream-out (transform feedback) buffer state.
    bool stream_out_en = false;
    uint64_t stream_out_va = 0;
    uint32_t stream_out_bytes = 0;
    uint32_t stream_out_dwords = 0;
    // Optional 2D textures bound to fragment sampler units 0..kMaxTextureUnits-1.
    TextureState tex[usc::kMaxTextureUnits]{};
};

// Maximum vertices (multiple of 3) accepted by one submit call.
constexpr uint32_t kMaxVertices = 8192u;

bool init(abi::IoRing& ring);
bool ready();
bool lost();
uint32_t max_pitch_pixels();

// Submit one triangle-list batch (already window-space; 3 vertices per
// triangle) with the compiled fragment shader.  Synchronous.
bool submit(const Target& target, const usc::FragProgram& frag,
            const gpu::sw::RasterVertex* vertices, uint32_t vertex_count,
            const float* extra_inputs = nullptr);

uint32_t draw_count();
uint32_t failure_count();
uint32_t retry_count();

// Hardware ISP occlusion query counter slots (0..kMaxOcQuerySlots-1).
constexpr uint32_t kMaxOcQuerySlots = 64u;
void reset_ocquery(uint16_t slot);
uint32_t read_ocquery(uint16_t slot);

// Hardware bring-up self-test: target parameterization, formats, preservation.
bool selftest(abi::IoRing& ring);

} // namespace pvr::rogue::raster
