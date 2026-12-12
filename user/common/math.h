// Freestanding floating-point trigonometry and vector math helpers
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

namespace usr {

inline constexpr float kPi    = 3.14159265358979323846f;
inline constexpr float kTwoPi = 6.28318530717958647692f;
inline constexpr float kHalfPi = 1.57079632679489661923f;

inline float fabsf(float x) {
    return (x < 0.0f) ? -x : x;
}

inline float sinf(float x) {
    // Range-reduce x into [-pi, pi].
    const float kInvTwoPi = 0.15915494309189533577f;
    const int32_t k = static_cast<int32_t>(x * kInvTwoPi + (x >= 0.0f ? 0.5f : -0.5f));
    x -= static_cast<float>(k) * kTwoPi;

    // Fold into [-pi/2, pi/2] using sin(pi - x) = sin(x).
    if (x > kHalfPi)       x =  kPi - x;
    else if (x < -kHalfPi) x = -kPi - x;

    // 9th-order Horner polynomial (max error < 1e-6 across [-pi/2, pi/2]).
    const float x2 = x * x;
    return x * (1.0f + x2 * (-0.16666667f + x2 * (0.008333331f + x2 * (-0.0001984090f + x2 * 2.7525562e-6f))));
}

inline float cosf(float x) {
    return sinf(x + kHalfPi);
}

inline float tanf(float x) {
    const float c = cosf(x);
    return (fabsf(c) > 1e-7f) ? (sinf(x) / c) : 0.0f;
}

inline float sqrtf(float x) {
    if (x <= 0.0f) return 0.0f;
    // Newton-Raphson from IEEE-754 half-exponent initial guess.
    union { float f; uint32_t u; } v{x};
    v.u = (v.u >> 1) + 0x1FC00000u;
    float g = v.f;
    g = 0.5f * (g + x / g);
    g = 0.5f * (g + x / g);
    g = 0.5f * (g + x / g);
    g = 0.5f * (g + x / g);
    return g;
}

} // namespace usr
