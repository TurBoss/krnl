// CPU transform, lighting, and clipping (T&L) interface
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/state.h"
#include <stddef.h>
#include <stdint.h>

namespace gpu::core::util {

// Column-major 4x4 matrix (OpenGL / Vulkan convention).
struct Mat4 {
    float m[16]{};

    static Mat4 identity() {
        Mat4 r{};
        r.m[0] = r.m[5] = r.m[10] = r.m[15] = 1.0f;
        return r;
    }
};

struct ClipVertex {
    float x, y, z, w; // Clip-space position
    float r, g, b, a; // Linear RGB [0..1]
    float u, v;       // Normalized texture coords
};

struct ScreenVertex {
    int32_t  x, y, z16;
    uint32_t rgb;
    int32_t  u16, v16, q16;
};

struct ScreenTri {
    ScreenVertex v[3];
};

// Multiply column-major 4x4 matrices: out = a * b.
Mat4 mat4_mul(const Mat4& a, const Mat4& b);

// Transform a model-space point (px, py, pz, 1) by MVP matrix into clip space.
ClipVertex transform_vertex(const Mat4& mvp, float px, float py, float pz,
                            float r, float g, float b, float u, float v, float a = 1.0f);

constexpr size_t kMaxClippedTris = 8;

// Clip a clip-space triangle against all 6 homogeneous frustum planes ([-w, w]^3),
// apply backface culling if configured, perspective-divide, and map to screen space.
// Writes up to kMaxClippedTris triangles into out_tris; returns triangle count.
size_t clip_and_project_tri(const ClipVertex& c0, const ClipVertex& c1, const ClipVertex& c2,
                            const ViewportState& vp, CullMode cull, ScreenTri out_tris[kMaxClippedTris],
                            bool front_ccw = true);

} // namespace gpu::core::util
