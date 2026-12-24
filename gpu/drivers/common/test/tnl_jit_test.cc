// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "drivers/common/tnl_jit.h"
#include <cassert>
#include <cstdio>
#include <cstring>

int main() {
    using namespace fb::tnl::mvp_jit;
    unsigned seed = 7;
    auto next = [&]() {
        seed = seed * 1664525u + 1013904223u;
        return (int(seed >> 8) - 8388608) * 0.00001f;
    };
    assert(!lookup(0) && !lookup(11) && !lookup(257));
    unsigned strides[] = {12, 16, 20, 24, 28, 32, 48, 64};
    for (unsigned stride : strides) {
        auto fn = lookup(stride);
        assert(fn && fn == lookup(stride));
        for (unsigned n = 0; n < 10000; ++n) {
            float m[16], src[64], out[16], ref[16];
            for (auto& v : m) v = next();
            for (auto& v : src) v = next();
            for (unsigned i = 0; i < 4; ++i) {
                const float* v = src + i * stride / 4;
                for (unsigned r = 0; r < 4; ++r)
                    ref[4*i+r] = m[r]*v[0] + m[4+r]*v[1] + m[8+r]*v[2] + m[12+r];
            }
            fn(m,src,out);
            assert(!memcmp(ref, out, sizeof(out)));
        }
    }
    assert(!lookup(80));
    // The projecting kernel against tnl.cc's mul3() and window()
    const float vp[16] = {-1.0f, -1.0f, -1.0f, 0.0f, 1.0f, 1.0f, 1.0f, 1.0f, 320.0f, -240.0f, 0.5f, 0.0f, 320.0f, 240.0f, 0.5f, 0.0f};
    unsigned inside = 0;
    for (unsigned stride : strides) {
        auto fn = lookup_proj(stride);
        assert(fn);
        for (unsigned n = 0; n < 10000; ++n) {
            float m[16], src[64], clip[16], win[16];
            for (auto& v : m) v = next();
            for (auto& v : src) v = next();
            const unsigned mask = fn(m, src, vp, clip, win);
            for (unsigned i = 0; i < 4; ++i) {
                const float* v = src + i * stride / 4;
                float c[4], w[4];
                for (unsigned r = 0; r < 4; ++r) c[r] = m[r]*v[0] + m[4+r]*v[1] + m[8+r]*v[2] + m[12+r];
                assert(!memcmp(c, clip + 4 * i, sizeof(c)));
                bool in = true;
                for (unsigned r = 0; r < 3; ++r) in &= c[r] - vp[r] * c[3] >= 0.0f && vp[4+r] * c[3] - c[r] >= 0.0f;
                assert(in == ((mask >> i & 1) != 0));
                if (!in) continue;
                const float iw = 1.0f / (c[3] > 1e-20f ? c[3] : 1e-20f);
                for (unsigned r = 0; r < 3; ++r) {
                    const float p = c[r] * iw;
                    w[r] = vp[12+r] + (p > vp[r] ? (p < vp[4+r] ? p : vp[4+r]) : vp[r]) * vp[8+r];
                }
                w[3] = iw > 1e-20f ? iw : 1e-20f;
                assert(!memcmp(w, win + 4 * i, sizeof(w)));
                ++inside;
            }
        }
    }
    assert(inside);
    printf("%u projected inside\n", inside);
    puts("PASS 640000 transformed and projected vertices, eight strides and cache overflow");
}
