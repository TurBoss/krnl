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

namespace {

inline uint8_t clip_outcode(const ClipVertex& v) {
    uint8_t oc = 0u;
    if (v.w <= 1e-4f || v.z + v.w < 0.0f) oc |= 0x01u; // Near (z >= -w)
    if (v.w - v.z < 0.0f)                 oc |= 0x02u; // Far  (z <= +w)
    if (v.x + v.w < 0.0f)                 oc |= 0x04u; // Left (x >= -w)
    if (v.w - v.x < 0.0f)                 oc |= 0x08u; // Right(x <= +w)
    if (v.y + v.w < 0.0f)                 oc |= 0x10u; // Bot  (y >= -w)
    if (v.w - v.y < 0.0f)                 oc |= 0x20u; // Top  (y <= +w)
    return oc;
}

inline float plane_dist(const ClipVertex& v, int plane) {
    switch (plane) {
        case 0: return v.z + v.w; // Near
        case 1: return v.w - v.z; // Far
        case 2: return v.x + v.w; // Left
        case 3: return v.w - v.x; // Right
        case 4: return v.y + v.w; // Bottom
        default: return v.w - v.y; // Top
    }
}

} // namespace

size_t clip_and_project_tri(const ClipVertex& c0, const ClipVertex& c1, const ClipVertex& c2,
                            const ViewportState& vp, CullMode cull, ScreenTri out_tris[kMaxClippedTris],
                            bool front_ccw) {
    const uint8_t oc0 = clip_outcode(c0);
    const uint8_t oc1 = clip_outcode(c1);
    const uint8_t oc2 = clip_outcode(c2);
    // Trivial reject: all 3 vertices outside the same frustum plane.
    if ((oc0 & oc1 & oc2) != 0u) return 0u;

    const uint8_t oc_any = oc0 | oc1 | oc2;
    ClipVertex poly_a[10]{c0, c1, c2};
    ClipVertex poly_b[10]{};
    ClipVertex* cur = poly_a;
    ClipVertex* nxt = poly_b;
    size_t poly_n = 3u;

    // Fast path: all 3 vertices strictly inside frustum -> skip clipping entirely.
    if (oc_any != 0u) {
        // First clip against w >= 1e-4f if any vertex is behind the eye so all subsequent
        // homogeneous plane intersections interpolate strictly inside [0, 1].
        if (c0.w <= 1e-4f || c1.w <= 1e-4f || c2.w <= 1e-4f) {
            size_t nxt_n = 0u;
            for (size_t i = 0u; i < poly_n; ++i) {
                const ClipVertex& a = cur[i];
                const ClipVertex& b = cur[(i + 1u) % poly_n];
                const float da = a.w - 1e-4f;
                const float db = b.w - 1e-4f;
                const bool in_a = (da >= 0.0f);
                const bool in_b = (db >= 0.0f);
                if (in_a) {
                    if (nxt_n < 10u) nxt[nxt_n++] = a;
                    if (!in_b && da != db) {
                        if (nxt_n < 10u) nxt[nxt_n++] = lerp_clip(a, b, da / (da - db));
                    }
                } else if (in_b && da != db) {
                    if (nxt_n < 10u) nxt[nxt_n++] = lerp_clip(a, b, da / (da - db));
                }
            }
            if (nxt_n < 3u) return 0u;
            ClipVertex* tmp = cur; cur = nxt; nxt = tmp;
            poly_n = nxt_n;
        }
        for (int plane = 0; plane < 6; ++plane) {
            size_t nxt_n = 0u;
            for (size_t i = 0u; i < poly_n; ++i) {
                const ClipVertex& a = cur[i];
                const ClipVertex& b = cur[(i + 1u) % poly_n];
                const float da = plane_dist(a, plane);
                const float db = plane_dist(b, plane);
                const bool in_a = (da >= 0.0f);
                const bool in_b = (db >= 0.0f);
                if (in_a) {
                    if (nxt_n < 10u) nxt[nxt_n++] = a;
                    if (!in_b && da != db) {
                        if (nxt_n < 10u) nxt[nxt_n++] = lerp_clip(a, b, da / (da - db));
                    }
                } else if (in_b && da != db) {
                    if (nxt_n < 10u) nxt[nxt_n++] = lerp_clip(a, b, da / (da - db));
                }
            }
            if (nxt_n < 3u) return 0u;
            ClipVertex* tmp = cur; cur = nxt; nxt = tmp;
            poly_n = nxt_n;
        }
    }

    ScreenVertex sv[10]{};
    for (size_t i = 0u; i < poly_n; ++i) sv[i] = to_screen(cur[i], vp);

    size_t out_n = 0u;
    for (size_t i = 1u; i + 1u < poly_n && out_n < kMaxClippedTris; ++i) {
        // Screen space has +Y down, so CCW in OpenGL (+Y up) has cross < 0.
        const int64_t dx1 = static_cast<int64_t>(sv[i].x) - sv[0].x;
        const int64_t dy1 = static_cast<int64_t>(sv[i].y) - sv[0].y;
        const int64_t dx2 = static_cast<int64_t>(sv[i + 1u].x) - sv[0].x;
        const int64_t dy2 = static_cast<int64_t>(sv[i + 1u].y) - sv[0].y;
        int64_t cross = dx1 * dy2 - dy1 * dx2;
        if (!front_ccw) cross = -cross;
        if (cull == CullMode::kBack && cross >= 0) continue;
        if (cull == CullMode::kFront && cross <= 0) continue;
        out_tris[out_n++] = ScreenTri{{sv[0], sv[i], sv[i + 1u]}};
    }
    return out_n;
}

} // namespace gpu::core::util
