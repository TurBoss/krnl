// Errors of the software float functions against GL_ARB_shader_precision, with the host's long double as reference
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include <cmath>
#include <cstdio>
#include "core/shader/fmath.h"
namespace fm = gpu::fmath;

static double ulps(float got, long double want) {
    const float w = static_cast<float>(want);
    if (std::isnan(w) || std::isnan(got)) return std::isnan(w) == std::isnan(got) ? 0 : 1e9;
    if (std::isinf(w) || std::isinf(got)) return w == got ? 0 : 1e9;
    if (std::fabs(w) < 0x1p-126f) return std::fabs(got) <= 0x1p-126f ? 0 : 1e9; // denormals may be flushed
    return static_cast<double>(std::fabs((static_cast<long double>(got) - want)) / std::ldexp(1.0L, std::ilogb(w) - 23));
}

int main() {
    double worst[6] = {};
    auto up = [&](int i, double e) { if (e > worst[i]) worst[i] = e; };
    uint64_t n = 0;
    for (uint64_t i = 0; i <= 0xffffffffull; i += 61, ++n) {
        const float x = fm::from_bits(static_cast<uint32_t>(i)), y = fm::from_bits(static_cast<uint32_t>(i * 2654435761u));
        up(0, ulps(fm::exp2(x), exp2l(x)));
        if (!(x < 0x1p-126f)) up(1, ulps(fm::log2(x), log2l(x))), up(2, ulps(fm::sqrt(x), sqrtl(x))), up(3, ulps(fm::rsqrt(x), 1 / sqrtl(x)));
        if (std::fabs(y) >= 0x1p-126f && std::fabs(y) <= 0x1p126f) up(4, ulps(x / y, static_cast<long double>(x) / y));
        const float b = fm::from_bits((static_cast<uint32_t>(i) & 0x03ffffffu) + 0x3e000000u), p = (y < 0 ? -1 : 1) * std::ldexp(1.0f + static_cast<float>(i % 8191) / 8192, static_cast<int>(i % 9) - 2);
        up(5, ulps(fm::pow(b, p), powl(b, p)));
    }
    const double limit[6] = {3, 3, 3, 2, 2.5, 16};
    const char* const name[6] = {"exp2", "log2", "sqrt", "inversesqrt", "a/b", "pow"};
    bool ok = n > 70000000;
    for (int i = 0; i < 6; ++i) std::printf("%-12s %.3f ulp, limit %.1f\n", name[i], worst[i], limit[i]), ok = ok && worst[i] <= limit[i];
    std::printf("%s\n", ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}
