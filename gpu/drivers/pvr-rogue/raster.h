// PowerVR Rogue BXE-4-32 persistent TA/3D programmable raster runtime
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "abi/ring.h"
#include "core/util/sw_pipe.h"
#include "drivers/pvr-rogue/target.h"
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
    uint32_t meta[usc::kTexMetaDwords]{};
};

// Shared registers a draw loads: units' sampler and image state (fallback image state for disabled units), then the
// TexMeta of the units the shader reads, behind the state of the units it declares
struct SharedState {
    uint32_t units = 1, dwords = usc::kTexStateDwords;
    uint32_t data[(usc::kTexStateDwords + usc::kTexMetaDwords) * usc::kMaxTextureUnits]{};
};

inline void build_shared_state(const usc::FragProgram& frag, const TextureState (&tex)[usc::kMaxTextureUnits],
                               uint64_t fallback_img0, uint64_t fallback_img1, SharedState& s) {
    s = SharedState{};
    for (uint32_t u = 0; u < usc::kMaxTextureUnits; ++u)
        if (tex[u].enabled) s.units = u + 1u;
    if (frag.meta_mask) s.units = frag.shared_units;
    s.dwords = frag.meta_mask ? usc::frag_shared_dwords(frag) : usc::kTexStateDwords * s.units;
    auto put64 = [&](uint32_t at, uint64_t v) {
        s.data[at] = static_cast<uint32_t>(v), s.data[at + 1u] = static_cast<uint32_t>(v >> 32u);
    };
    for (uint32_t u = 0; u < s.units; ++u) {
        const TextureState& tx = tex[u];
        const uint32_t at = u * usc::kTexStateDwords;
        put64(at + 0u, tx.enabled ? tx.sampler_word0 : 0u);
        put64(at + 2u, tx.enabled ? tx.sampler_word1 : 0u);
        put64(at + 4u, tx.enabled ? tx.image_word0 : fallback_img0);
        put64(at + 6u, tx.enabled ? tx.image_word1 : fallback_img1);
        if (frag.meta_mask & (1u << u))
            for (uint32_t k = 0; k < usc::kTexMetaDwords; ++k) s.data[usc::tex_meta_reg(s.units, u) + k] = tx.meta[k];
    }
}

struct ColorTarget {
    uint64_t gpu_va = 0;
    uint32_t pitch = 0; // bytes
    RtFmt fmt = RtFmt::kBgra8;
};

struct Target {
    uint64_t gpu_va = 0;
    uint32_t width = 0, height = 0;
    uint32_t pitch = 0; // bytes
    RtFmt fmt = RtFmt::kBgra8;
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

// Background load-op image of the target and the PBE words that store it (raster.cc, test/prim_test.cc)
inline uint64_t target_tex_image_word0(const Target& tgt) {
    const RtFormat f = rt_format(tgt.fmt);
    return tex_image_word0(tgt.width, tgt.height, f.tex_fmt, f.tex_swiz[0], f.tex_swiz[1], f.tex_swiz[2], f.tex_swiz[3]);
}
inline uint64_t target_tex_image_word1(const Target& tgt) {
    const RtFormat f = rt_format(tgt.fmt);
    return tex_image_word1(tgt.pitch / f.bpp, tgt.gpu_va, f.alpha_msb, 1u);
}
inline uint64_t target_pbe_word0(RtFmt fmt, uint32_t pitch, bool downsample) {
    const RtFormat f = rt_format(fmt);
    return pbe_word0(pitch / f.bpp, f.pbe_swiz[0], f.pbe_swiz[1], f.pbe_swiz[2], f.pbe_swiz[3], 0u, downsample);
}
inline uint64_t target_pbe_word1(const Target& tgt) { return pbe_word1(tgt.width, tgt.height); }
inline uint32_t target_pbe_state_word1(const Target& tgt) { return pbe_state_word1(tgt.gpu_va, rt_format(tgt.fmt).packmode); }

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
