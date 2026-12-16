// Freestanding count of leading zeros for UltraSPARC, which has no such instruction.
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include <stdint.h>

extern "C" int __clzdi2(uint64_t value) {
    int n = 0;
    for (unsigned half = 32; half; half /= 2) {
        if (value >> (64 - half)) continue;
        value <<= half;
        n += static_cast<int>(half);
    }
    return value ? n : 64;
}
