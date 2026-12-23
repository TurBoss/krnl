// Exhaustive check of the software float sqrt and int64 helpers against the host FPU
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include <cmath>
#include <cstdio>
#include <initializer_list>
#include "core/shader/fmath.h"
namespace fm = gpu::fmath;
int main() {
    uint64_t bad = 0, n = 0;
    for (uint64_t i = 0; i <= 0xffffffffull; ++i) {
        const float x = fm::from_bits(static_cast<uint32_t>(i));
        const float a = fm::sqrt(x), b = std::sqrt(x);
        ++n;
        if (fm::bits(a) != fm::bits(b) && !(std::isnan(a) && std::isnan(b))) {
            if (bad++ < 5) printf("x=%08x soft=%08x hw=%08x\n", (unsigned)i, fm::bits(a), fm::bits(b));
        }
    }
    uint64_t badc = 0;
    for (int64_t v : {0ll, 1ll, -1ll, 4294967295ll, -4294967296ll, 123456789012345ll, -(1ll << 52) + 7, (1ll << 53) - 1})
        if (fm::i64f(v) != static_cast<float>(v)) ++badc;
    for (double d : {0.0, 0.7, -0.7, 1.5, -2.5, 123456.9, -1e15, 4503599627370495.5})
        if (fm::trunc_d(d) != std::trunc(d)) ++badc;
    printf("sqrt: %llu values, %llu mismatches; conversions: %llu mismatches\n", (unsigned long long)n,
           (unsigned long long)bad, (unsigned long long)badc);
    return bad || badc;
}
