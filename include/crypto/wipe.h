// Erasing and comparing secrets
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

namespace crypto {

// The barrier keeps the compiler from dropping the store to memory that nobody reads again.
inline void wipe(void* p, size_t n) {
    __builtin_memset(p, 0, n);
    asm volatile("" : : "r"(p) : "memory");
}

// Takes the same time wherever the first difference is.
inline bool equal(const void* a, const void* b, size_t n) {
    auto *x = static_cast<const uint8_t*>(a), *y = static_cast<const uint8_t*>(b);
    uint32_t d = 0;
    for (size_t i = 0; i < n; ++i) {
        d |= static_cast<uint32_t>(x[i] ^ y[i]);
        asm volatile("" : "+r"(d));
    }
    return d == 0;
}

} // namespace crypto
