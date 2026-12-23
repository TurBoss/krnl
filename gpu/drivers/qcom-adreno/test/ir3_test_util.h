// Shared helpers of the Adreno ir3 code generator host tests
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/qcom-adreno/ir3_cg.h"

#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <random>
#include <string>

namespace ir3test {

inline int fails = 0;
inline uint64_t checks = 0, shaders = 0, invocations = 0, emu_instrs = 0, divergent = 0;
inline uint32_t max_parked = 0;

inline void check(bool ok, const std::string& what) {
    ++checks;
    if (!ok) {
        ++fails;
        if (fails < 40) std::printf("FAIL %s\n", what.c_str());
    }
}

// Comparison of a result
struct Tol {
    bool floats = false;
    uint32_t ulps = 0;
    float abs = 0, rel = 0;
};

// Random floats of moderate magnitude, with some exact specials, never denormal or NaN
inline uint32_t rfloat(std::mt19937& r, float range) {
    const uint32_t k = r() % 16;
    if (k == 0) return 0;
    if (k == 1) return 0x80000000u;
    if (k == 2) return std::bit_cast<uint32_t>(r() & 1 ? 1.0f : -1.0f);
    if (k == 3) return std::bit_cast<uint32_t>(static_cast<float>(static_cast<int32_t>(r() % 41) - 20) * 0.5f);
    const float f = std::ldexp(static_cast<float>(r() & 0xffffff) / 16777216.0f + 0.5f, static_cast<int>(r() % 24) - 12);
    const float v = (r() & 1 ? f : -f) * range / 2048.0f;
    return std::bit_cast<uint32_t>(std::fpclassify(v) == FP_SUBNORMAL ? 0.0f : v);
}
inline uint32_t rint_special(std::mt19937& r) {
    static const uint32_t sp[] = {0, 1, 2, 3, 0xffffffffu, 0xfffffffeu, 0x80000000u, 0x7fffffffu, 0x80000001u, 31, 32, 33, 0x10000, 0xffff, 0x1000000};
    return r() % 3 == 0 ? sp[r() % (sizeof(sp) / sizeof(sp[0]))] : r() % 5 == 0 ? r() % 64 : static_cast<uint32_t>(r());
}

inline uint32_t ulp_dist(uint32_t a, uint32_t b) {
    auto key = [](uint32_t x) { return x & 0x80000000u ? 0x80000000u - (x & 0x7fffffffu) : 0x80000000u + x; };
    const uint32_t ka = key(a), kb = key(b);
    return ka > kb ? ka - kb : kb - ka;
}

inline bool same(uint32_t got, uint32_t want, const Tol& t) {
    if (got == want) return true;
    if (!t.floats) return false;
    const float g = std::bit_cast<float>(got), w = std::bit_cast<float>(want);
    if (std::isnan(g) && std::isnan(w)) return true;
    // flushed denormals
    const bool gz = g == 0 || std::fpclassify(g) == FP_SUBNORMAL, wz = w == 0 || std::fpclassify(w) == FP_SUBNORMAL;
    if (gz && wz) return true;
    if (std::isinf(g) || std::isinf(w)) return false;
    if (ulp_dist(got, want) <= t.ulps) return true;
    const float d = std::fabs(g - w);
    return d <= t.abs || d <= t.rel * std::fabs(w);
}

inline std::string disasm(const fb::adreno::ir3::Compiled& c, fb::adreno::ir3::Gen gen) {
    gpu::Vec<char> t;
    fb::adreno::ir3::disasm_words(c.words.data(), c.instrs, gen, t);
    return std::string(t.data(), t.size());
}

} // namespace ir3test
