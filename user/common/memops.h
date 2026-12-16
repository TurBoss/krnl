// Memory block primitives shared by libusr and libc
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

namespace usr::memops {

// Word of any alignment and type; strict alignment targets load and store it by bytes
using Word [[gnu::may_alias, gnu::aligned(1)]] = uintptr_t;
constexpr size_t kW = sizeof(uintptr_t);

inline void copy_up(void* dst, const void* src, size_t n) {
    auto* d = static_cast<uint8_t*>(dst);
    const auto* s = static_cast<const uint8_t*>(src);
    for (; n >= kW; n -= kW, d += kW, s += kW) *reinterpret_cast<Word*>(d) = *reinterpret_cast<const Word*>(s);
    while (n--) *d++ = *s++;
}

inline void copy_down(void* dst, const void* src, size_t n) {
    auto* d = static_cast<uint8_t*>(dst) + n;
    const auto* s = static_cast<const uint8_t*>(src) + n;
    for (; n >= kW; n -= kW) d -= kW, s -= kW, *reinterpret_cast<Word*>(d) = *reinterpret_cast<const Word*>(s);
    while (n--) *--d = *--s;
}

inline void fill(void* dst, uint8_t v, size_t n) {
    auto* d = static_cast<uint8_t*>(dst);
    const uintptr_t w = ~uintptr_t{0} / 0xffu * v; // v in every byte
    for (; n >= kW; n -= kW, d += kW) *reinterpret_cast<Word*>(d) = w;
    while (n--) *d++ = v;
}

inline int compare(const void* a, const void* b, size_t n) {
    const auto* x = static_cast<const uint8_t*>(a);
    const auto* y = static_cast<const uint8_t*>(b);
    for (; n >= kW && *reinterpret_cast<const Word*>(x) == *reinterpret_cast<const Word*>(y); n -= kW) x += kW, y += kW;
    for (; n; --n, ++x, ++y)
        if (*x != *y) return static_cast<int>(*x) - static_cast<int>(*y);
    return 0;
}

} // namespace usr::memops
