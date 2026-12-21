// Freestanding kernel memcpy, memmove, memset, and memcmp routines
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#define KRNL_MEM_IMPL
#include "kern/mem.h"

#include <stddef.h>
#include <stdint.h>

extern "C" {

void* memset(void* dst, int c, size_t n) {
    auto* p = static_cast<uint8_t*>(dst);
    const uint8_t b = static_cast<uint8_t>(c);
    while (n > 0 && (reinterpret_cast<uintptr_t>(p) & (sizeof(uintptr_t) - 1u)) != 0) {
        *p++ = b;
        --n;
    }
    if (n >= sizeof(uintptr_t)) {
        uintptr_t w = b;
        w |= (w << 8);
        w |= (w << 16);
#if __SIZEOF_POINTER__ == 8
        w |= (w << 32);
#endif
        auto* wp = reinterpret_cast<uintptr_t*>(p);
        while (n >= sizeof(uintptr_t)) {
            *wp++ = w;
            n -= sizeof(uintptr_t);
        }
        p = reinterpret_cast<uint8_t*>(wp);
    }
    while (n-- > 0) *p++ = b;
    return dst;
}

void* memcpy(void* dst, const void* src, size_t n) {
    auto* d = static_cast<uint8_t*>(dst);
    const auto* s = static_cast<const uint8_t*>(src);
    if (((reinterpret_cast<uintptr_t>(d) ^ reinterpret_cast<uintptr_t>(s)) & (sizeof(uintptr_t) - 1u)) == 0) {
        while (n > 0 && (reinterpret_cast<uintptr_t>(d) & (sizeof(uintptr_t) - 1u)) != 0) {
            *d++ = *s++;
            --n;
        }
        auto* dw = reinterpret_cast<uintptr_t*>(d);
        const auto* sw = reinterpret_cast<const uintptr_t*>(s);
        while (n >= sizeof(uintptr_t)) {
            *dw++ = *sw++;
            n -= sizeof(uintptr_t);
        }
        d = reinterpret_cast<uint8_t*>(dw);
        s = reinterpret_cast<const uint8_t*>(sw);
    }
    while (n-- > 0) *d++ = *s++;
    return dst;
}

void* memmove(void* dst, const void* src, size_t n) {
    auto* d = static_cast<uint8_t*>(dst);
    const auto* s = static_cast<const uint8_t*>(src);
    if (d < s) {
        for (size_t i = 0; i < n; ++i) {
            d[i] = s[i];
        }
    } else if (d > s) {
        for (size_t i = n; i > 0; --i) {
            d[i - 1] = s[i - 1];
        }
    }
    return dst;
}

int memcmp(const void* a, const void* b, size_t n) {
    const auto* pa = static_cast<const uint8_t*>(a);
    const auto* pb = static_cast<const uint8_t*>(b);
    for (size_t i = 0; i < n; ++i) {
        if (pa[i] != pb[i]) return static_cast<int>(pa[i]) - static_cast<int>(pb[i]);
    }
    return 0;
}

} // extern "C"
