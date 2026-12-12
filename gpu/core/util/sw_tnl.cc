// CPU transform, lighting, fog, and frustum clipping (T&L) pipeline
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "core/util/sw_tnl.h"

namespace gpu::core::util {
namespace {

ClipVertex lerp_clip(const ClipVertex& a, const ClipVertex& b, float t) {
    return ClipVertex{
        a.x + (b.x - a.x) * t,
        a.y + (b.y - a.y) * t,
        a.z + (b.z - a.z) * t,
        a.w + (b.w - a.w) * t,
        a.r + (b.r - a.r) * t,
        a.g + (b.g - a.g) * t,
        a.b + (b.b - a.b) * t,
        a.a + (b.a - a.a) * t,
        a.u + (b.u - a.u) * t,
        a.v + (b.v - a.v) * t,
    };
}

uint8_t clamp_u8(float f) {
    if (f <= 0.0f) return 0u;
    if (f >= 1.0f) return 255u;
    return static_cast<uint8_t>(f * 255.0f);
}

ScreenVertex to_screen(const ClipVertex& c, const ViewportState& vp) {
    const float inv_w = (c.w > 1e-6f) ? (1.0f / c.w) : 1.0f;
    const float nx = c.x * inv_w, ny = c.y * inv_w, nz = c.z * inv_w;
    const float sx = vp.x + (nx * 0.5f + 0.5f) * vp.width;
    const float sy = vp.y + (0.5f - ny * 0.5f) * vp.height;
    float zc = vp.min_depth + (nz * 0.5f + 0.5f) * (vp.max_depth - vp.min_depth);
    if (zc < 0.0f) zc = 0.0f;
    if (zc > 1.0f) zc = 1.0f;
    const uint32_t rgb = (static_cast<uint32_t>(clamp_u8(c.a)) << 24) |
                         (static_cast<uint32_t>(clamp_u8(c.r)) << 16) |
                         (static_cast<uint32_t>(clamp_u8(c.g)) << 8)  |
                         static_cast<uint32_t>(clamp_u8(c.b));
    return ScreenVertex{
        static_cast<int32_t>(sx),
        static_cast<int32_t>(sy),
        static_cast<int32_t>(zc * 65535.0f),
        rgb,
        static_cast<int32_t>(c.u * 65536.0f),
        static_cast<int32_t>(c.v * 65536.0f),
        static_cast<int32_t>(inv_w * 65536.0f),
    };
}

} // namespace

Mat4 mat4_mul(const Mat4& a, const Mat4& b) {
    Mat4 r{};
    for (int col = 0; col < 4; ++col) {
        for (int row = 0; row < 4; ++row) {
            float sum = 0.0f;
            for (int k = 0; k < 4; ++k) sum += a.m[k * 4 + row] * b.m[col * 4 + k];
            r.m[col * 4 + row] = sum;
        }
    }
    return r;
}

ClipVertex transform_vertex(const Mat4& mvp, float px, float py, float pz,
                            float r, float g, float b, float u, float v, float a) {
    return ClipVertex{
        mvp.m[0] * px + mvp.m[4] * py + mvp.m[8]  * pz + mvp.m[12],
        mvp.m[1] * px + mvp.m[5] * py + mvp.m[9]  * pz + mvp.m[13],
        mvp.m[2] * px + mvp.m[6] * py + mvp.m[10] * pz + mvp.m[14],
        mvp.m[3] * px + mvp.m[7] * py + mvp.m[11] * pz + mvp.m[15],
        r, g, b, a, u, v,
    };
}

size_t clip_and_project_tri(const ClipVertex& c0, const ClipVertex& c1, const ClipVertex& c2,
                            const ViewportState& vp, CullMode cull, ScreenTri out_tris[2],
                            bool front_ccw) {
    // Sutherland-Hodgman clip against OpenGL near plane: z + w >= 0 (and w > 1e-4).
    const ClipVertex in_v[3] = {c0, c1, c2};
    ClipVertex poly[4]{};
    size_t poly_n = 0;
    for (size_t i = 0; i < 3u; ++i) {
        const ClipVertex& a = in_v[i];
        const ClipVertex& b = in_v[(i + 1u) % 3u];
        const float da = a.z + a.w, db = b.z + b.w;
        const bool in_a = (da >= 0.0f && a.w > 1e-4f), in_b = (db >= 0.0f && b.w > 1e-4f);
        if (in_a) {
            if (poly_n < 4u) poly[poly_n++] = a;
            if (!in_b && da != db) {
                if (poly_n < 4u) poly[poly_n++] = lerp_clip(a, b, da / (da - db));
            }
        } else if (in_b && da != db) {
            if (poly_n < 4u) poly[poly_n++] = lerp_clip(a, b, da / (da - db));
        }
    }
    if (poly_n < 3u) return 0u;

    ScreenVertex sv[4]{};
    for (size_t i = 0; i < poly_n; ++i) sv[i] = to_screen(poly[i], vp);

    size_t out_n = 0;
    for (size_t i = 1; i + 1u < poly_n; ++i) {
        // Screen space has +Y down, so CCW in OpenGL (+Y up) has cross < 0.
        int32_t cross = (sv[i].x - sv[0].x) * (sv[i + 1u].y - sv[0].y) -
                        (sv[i].y - sv[0].y) * (sv[i + 1u].x - sv[0].x);
        if (!front_ccw) cross = -cross;
        if (cull == CullMode::kBack && cross >= 0) continue;
        if (cull == CullMode::kFront && cross <= 0) continue;
        out_tris[out_n++] = ScreenTri{{sv[0], sv[i], sv[i + 1u]}};
    }
    return out_n;
}

} // namespace gpu::core::util
