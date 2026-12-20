// Juniper VLIW5 directional vertex lighting.
// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include "core/fixed.h"
#include "core/shader/fmath.h"

namespace fb::juniper {

inline bool fixed_light_supported(const gpu::pipe::Fixed& f, uint32_t flags) {
    // One directional light, front ambient and diffuse tracked by glColor.
    // The local viewer only affects specular, which must contribute zero.
    const auto& light = f.light[0];
    if (f.lights != 1 || light.position[3] != 0 || light.spot_cos != -1 ||
        (flags & abi::kPipeRsTwoSide) || (f.light_flags & abi::kPipeLtRescaleNormal) ||
        f.track >= abi::kPipeMatVertex || (f.track & 15) != (abi::kPipeMatAmbient | abi::kPipeMatDiffuse))
        return false;
    for (unsigned i = 0; i < 3; ++i)
        if (f.mat[0].emission[i] != 0 || (f.mat[0].specular[i] != 0 && light.specular[i] != 0)) return false;
    return true;
}

// KC0[4..7] hold inverse-transpose rows with zeros in the fourth row and column.
// KC0[8..10] hold eye-space direction, diffuse and combined ambient respectively.
inline void fixed_light_constants(volatile uint32_t* kc, const gpu::pipe::Fixed& f) {
    auto store = [&](unsigned i, float v) { kc[i] = abi::cpu_to_le32(gpu::fmath::bits(v)); };
    const float* m = f.modelview.m;
    float cofactor[4][4]{};
    for (unsigned r = 0; r < 3; ++r) {
        const unsigned a = (r + 1) % 3, b = (r + 2) % 3;
        for (unsigned c = 0; c < 3; ++c) {
            const unsigned u = (c + 1) % 3 * 4, v = (c + 2) % 3 * 4;
            cofactor[r][c] = m[u + a] * m[v + b] - m[u + b] * m[v + a];
        }
    }
    const float det = m[0]*cofactor[0][0] + m[1]*cofactor[1][0] + m[2]*cofactor[2][0];
    const float scale = det != 0 ? 1.0f / det : 1.0f;
    for (unsigned r = 0; r < 4; ++r)
        for (unsigned c = 0; c < 4; ++c) store(16 + r*4 + c, cofactor[r][c] * scale);
    const auto& l = f.light[0];
    const auto* p = l.position;
    const float len2 = p[0]*p[0] + p[1]*p[1] + p[2]*p[2];
    const float inv = len2 > 0 ? gpu::fmath::rsqrt(len2) : 0;
    for (unsigned i = 0; i < 4; ++i) {
        store(32 + i, p[i] * inv);
        store(36 + i, i == 3 ? 0 : l.diffuse[i]);
        store(40 + i, i == 3 ? 1 : f.ambient[i] + l.ambient[i]);
    }
}

// Append to the MVP clause. R4 = object normal, R6 = transformed normal,
// R7.x = light cosine, R7.y = inverse normal length. Preserve diffuse alpha.
inline unsigned fixed_light_shader(volatile uint32_t* dst, bool normalize) {
    unsigned slots = 0;
    auto op = [&](unsigned code, unsigned d, unsigned i, unsigned a, unsigned x, unsigned b, unsigned y,
                  bool last, bool write = true, bool clamp = false) {
        dst[2*slots] = abi::cpu_to_le32(a | (x << 10) | (b << 13) | (y << 23) | (uint32_t(last) << 31));
        dst[2*slots + 1] = abi::cpu_to_le32((uint32_t(write) << 4) | (code << 7) | (d << 21) | (i << 29) |
                                            (uint32_t(clamp) << 31));
        ++slots;
    };
    auto dot = [&](unsigned d, unsigned lane, unsigned a, unsigned b) {
        for (unsigned i = 0; i < 4; ++i) op(0xbe, d, i, a, i, b, i, i == 3, i == lane);
    };
    for (unsigned row = 0; row < 4; ++row) dot(6, row, 4, 132 + row);
    dot(7, 0, 6, 136);
    if (normalize) {
        dot(7, 1, 6, 6);
        op(0x89, 7, 1, 7, 1, 248, 0, true); // RECIPSQRT_IEEE
        op(1, 7, 0, 7, 0, 7, 1, true); // legacy MUL maps zero times infinity to zero
    }
    op(3, 7, 0, 7, 0, 248, 0, true); // MAX(N.L, 0)
    for (unsigned i = 0; i < 4; ++i) op(1, 6, i, 7, 0, 137, i, i == 3);
    for (unsigned i = 0; i < 4; ++i) op(0, 6, i, 6, i, 138, i, i == 3);
    for (unsigned i = 0; i < 4; ++i) op(1, 2, i, 2, i, 6, i, i == 3, true, true);
    return slots;
}

} // namespace fb::juniper
