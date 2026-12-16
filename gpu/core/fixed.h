// Fixed-function state of PipeLevel::kFixed draws
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "abi/drm.h"

namespace gpu::pipe {

constexpr float kMaxPointSize = 2048.0f, kMaxLineWidth = 64.0f; // of the raster state, pixels

struct Mat4 {
    float m[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1}; // columns
};

struct FixedUnit {
    uint32_t flags = 0; // abi::kPipeEnv*
    abi::PipeTexEnv env{};
    abi::PipeTexGen gen[4]{};
    float plane[4][4]{};
    Mat4 matrix;
};

struct Fixed {
    Mat4 modelview, projection;
    float clip[abi::kPipeFixedClipPlanes][4]{}; // eye space
    uint32_t light_flags = 0, track = 0;        // abi::kPipeLt*, abi::kPipeMat* (<< 4: back), kPipeMatVertex
    float ambient[4] = {0.2f, 0.2f, 0.2f, 1.0f};
    abi::PipeMaterial mat[2]{};
    uint32_t lights = 0; // enabled ones
    abi::PipeLight light[abi::kPipeFixedLights]{};
    FixedUnit unit[abi::kPipeFixedUnits];
    uint32_t frag_flags = 0; // abi::kPipeFrag*
    abi::PipeFog fog = abi::PipeFog::kOff;
    float fog_color[3]{}, fog_density = 1.0f, fog_start = 0.0f, fog_end = 1.0f;
    abi::PipeCompare alpha_func = abi::PipeCompare::kAlways;
    float alpha_ref = 0.0f;
    float point_min = 0.0f, point_max = kMaxPointSize, point_atten[3] = {1.0f, 0.0f, 0.0f};
};

// The secondary colour is added after texturing
inline bool color_sum(const Fixed& f) {
    return (f.frag_flags & abi::kPipeFragColorSum) ||
           (f.light_flags & (abi::kPipeLtEnable | abi::kPipeLtSepSpecular)) == (abi::kPipeLtEnable | abi::kPipeLtSepSpecular);
}

} // namespace gpu::pipe
