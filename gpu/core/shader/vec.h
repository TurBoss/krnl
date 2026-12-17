// Four-lane vectors of the software pipeline: compiler vector types with the exact semantics of fmath.h
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

namespace gpu {

typedef float VF __attribute__((vector_size(16), may_alias));
typedef int32_t VI __attribute__((vector_size(16), may_alias));
typedef uint32_t VU __attribute__((vector_size(16), may_alias));

inline VF splat(float f) { return VF{f, f, f, f}; }
inline VU splat(uint32_t u) { return VU{u, u, u, u}; }
inline VF vsel(VI m, VF a, VF b) { return reinterpret_cast<VF>((m & reinterpret_cast<VI>(a)) | (~m & reinterpret_cast<VI>(b))); }
inline VU vsel(VI m, VU a, VU b) { return reinterpret_cast<VU>((m & reinterpret_cast<VI>(a)) | (~m & reinterpret_cast<VI>(b))); }
inline VF vmin(VF a, VF b) { return vsel((b < a) | (a != a), b, a); }
inline VF vmax(VF a, VF b) { return vsel((b > a) | (a != a), b, a); }
inline VF vclamp(VF x, VF lo, VF hi) { return vsel(x > lo, vsel(x < hi, x, hi), lo); } // NaN -> lo
inline VF vsat(VF x) {
    const VF one = splat(1.0f), t = vsel(x < one, x, one);
    return reinterpret_cast<VF>((x > splat(0.0f)) & reinterpret_cast<VI>(t));
}

// Largest integers not above x, |x| < 2^31
inline VI vifloor(VF x) {
    const VI i = __builtin_convertvector(x, VI);
    return i + (__builtin_convertvector(i, VF) > x);
}

// Bit l of the result: lane l of a comparison result is true
inline uint32_t vbits(VI m) {
#ifdef __SSE__
    return static_cast<uint32_t>(__builtin_ia32_movmskps(reinterpret_cast<VF>(m)));
#else
    return static_cast<uint32_t>((m[0] & 1) | (m[1] & 2) | (m[2] & 4) | (m[3] & 8));
#endif
}
inline VI vmask(uint32_t lanes) {
    const VI bit = {1, 2, 4, 8}, v = {int32_t(lanes), int32_t(lanes), int32_t(lanes), int32_t(lanes)};
    return (v & bit) != VI{};
}

} // namespace gpu
