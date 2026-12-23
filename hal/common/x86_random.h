// Random number generator of x86 CPUs: RDSEED, else RDRAND
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "x86_hwreg.h"

namespace hal::x86 {

inline bool random_word(bool seed, uintptr_t* out) {
    for (int i = 0; i < 64; ++i) {
        bool ok;
        if (seed) asm volatile("rdseed %0" : "=r"(*out), "=@ccc"(ok));
        else asm volatile("rdrand %0" : "=r"(*out), "=@ccc"(ok));
        if (ok) return true;
        asm volatile("pause");
    }
    return false;
}

inline bool random_op(uint64_t* out) {
    const uint32_t leaves = cpuid_native(nullptr, 0, 0).a;
    const bool rdrand = leaves >= 1 && (cpuid_native(nullptr, 1, 0).c & (1u << 30));
    const bool rdseed = leaves >= 7 && (cpuid_native(nullptr, 7, 0).b & (1u << 18));
    if (!rdrand && !rdseed) return false;
    uint64_t v = 0;
    for (size_t i = 0; i < sizeof(v) / sizeof(uintptr_t); ++i) {
        uintptr_t w = 0;
        if (!(rdseed && random_word(true, &w)) && !(rdrand && random_word(false, &w))) return false;
        if (!w || w == ~uintptr_t{0}) return false; // what some AMD CPUs return after suspend
        v = (v << (sizeof(w) * 4) << (sizeof(w) * 4)) | w;
    }
    *out = v;
    return true;
}

} // namespace hal::x86
