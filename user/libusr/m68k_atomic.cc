// Motorola 68000 (68030/68040) 64-bit atomic helpers and libgcc bit/shift shims
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include <stddef.h>
#include <stdint.h>

namespace {
alignas(4) volatile uint32_t g_atomic_lock = 0;

inline void lock() {
    uint32_t expected = 0;
    do {
        expected = 0;
        asm volatile("cas.l %0, %2, %1"
                     : "+d"(expected), "+m"(g_atomic_lock)
                     : "d"(1u)
                     : "memory", "cc");
    } while (expected != 0u);
}

inline void unlock() {
    asm volatile("" ::: "memory");
    g_atomic_lock = 0;
    asm volatile("" ::: "memory");
}
} // namespace

extern "C" {

uint64_t __atomic_load_8(const volatile void* p, int) {
    lock();
    const uint64_t v = *static_cast<const volatile uint64_t*>(p);
    unlock();
    return v;
}

void __atomic_store_8(volatile void* p, uint64_t v, int) {
    lock();
    *static_cast<volatile uint64_t*>(p) = v;
    unlock();
}

uint64_t __atomic_exchange_8(volatile void* p, uint64_t v, int) {
    lock();
    const uint64_t old = *static_cast<volatile uint64_t*>(p);
    *static_cast<volatile uint64_t*>(p) = v;
    unlock();
    return old;
}

bool __atomic_compare_exchange_8(volatile void* p, void* exp, uint64_t des, bool, int, int) {
    lock();
    const uint64_t cur = *static_cast<volatile uint64_t*>(p);
    auto* ep = static_cast<uint64_t*>(exp);
    const bool ok = (cur == *ep);
    if (ok) *static_cast<volatile uint64_t*>(p) = des;
    else *ep = cur;
    unlock();
    return ok;
}

uint64_t __atomic_fetch_add_8(volatile void* p, uint64_t v, int) {
    lock();
    const uint64_t old = *static_cast<volatile uint64_t*>(p);
    *static_cast<volatile uint64_t*>(p) = old + v;
    unlock();
    return old;
}

uint64_t __atomic_fetch_sub_8(volatile void* p, uint64_t v, int) {
    lock();
    const uint64_t old = *static_cast<volatile uint64_t*>(p);
    *static_cast<volatile uint64_t*>(p) = old - v;
    unlock();
    return old;
}

uint64_t __atomic_fetch_or_8(volatile void* p, uint64_t v, int) {
    lock();
    const uint64_t old = *static_cast<volatile uint64_t*>(p);
    *static_cast<volatile uint64_t*>(p) = old | v;
    unlock();
    return old;
}

uint64_t __atomic_fetch_and_8(volatile void* p, uint64_t v, int) {
    lock();
    const uint64_t old = *static_cast<volatile uint64_t*>(p);
    *static_cast<volatile uint64_t*>(p) = old & v;
    unlock();
    return old;
}

uint64_t __sync_fetch_and_add_8(volatile void* p, uint64_t v) { return __atomic_fetch_add_8(p, v, 0); }
uint64_t __sync_fetch_and_sub_8(volatile void* p, uint64_t v) { return __atomic_fetch_sub_8(p, v, 0); }
uint64_t __sync_add_and_fetch_8(volatile void* p, uint64_t v) { return __atomic_fetch_add_8(p, v, 0) + v; }
uint64_t __sync_sub_and_fetch_8(volatile void* p, uint64_t v) { return __atomic_fetch_sub_8(p, v, 0) - v; }
uint64_t __sync_val_compare_and_swap_8(volatile void* p, uint64_t oldv, uint64_t newv) {
    uint64_t exp = oldv;
    (void)__atomic_compare_exchange_8(p, &exp, newv, false, 0, 0);
    return exp;
}
void __sync_synchronize() { asm volatile("" ::: "memory"); }

int __clzsi2(uint32_t x) {
    if (!x) return 32;
    int n = 0;
    if ((x & 0xFFFF0000u) == 0) { n += 16; x <<= 16; }
    if ((x & 0xFF000000u) == 0) { n += 8;  x <<= 8; }
    if ((x & 0xF0000000u) == 0) { n += 4;  x <<= 4; }
    if ((x & 0xC0000000u) == 0) { n += 2;  x <<= 2; }
    if ((x & 0x80000000u) == 0) { n += 1; }
    return n;
}
int __ctzsi2(uint32_t x) {
    if (!x) return 32;
    int n = 0;
    if ((x & 0x0000FFFFu) == 0) { n += 16; x >>= 16; }
    if ((x & 0x000000FFu) == 0) { n += 8;  x >>= 8; }
    if ((x & 0x0000000Fu) == 0) { n += 4;  x >>= 4; }
    if ((x & 0x00000003u) == 0) { n += 2;  x >>= 2; }
    if ((x & 0x00000001u) == 0) { n += 1; }
    return n;
}
int __clzdi2(uint64_t x) {
    const uint32_t hi = static_cast<uint32_t>(x >> 32);
    return hi ? __clzsi2(hi) : 32 + __clzsi2(static_cast<uint32_t>(x));
}
int __ctzdi2(uint64_t x) {
    const uint32_t lo = static_cast<uint32_t>(x);
    return lo ? __ctzsi2(lo) : 32 + __ctzsi2(static_cast<uint32_t>(x >> 32));
}
int __ffssi2(uint32_t x) { return x ? __ctzsi2(x) + 1 : 0; }

uint64_t __muldi3(uint64_t a, uint64_t b) {
    const uint32_t a_lo = static_cast<uint32_t>(a);
    const uint32_t a_hi = static_cast<uint32_t>(a >> 32);
    const uint32_t b_lo = static_cast<uint32_t>(b);
    const uint32_t b_hi = static_cast<uint32_t>(b >> 32);
    const uint32_t a0 = a_lo & 0xFFFFu, a1 = a_lo >> 16;
    const uint32_t b0 = b_lo & 0xFFFFu, b1 = b_lo >> 16;
    const uint32_t p00 = a0 * b0;
    const uint32_t p01 = a0 * b1;
    const uint32_t p10 = a1 * b0;
    const uint32_t p11 = a1 * b1;
    const uint32_t mid = (p00 >> 16) + (p01 & 0xFFFFu) + (p10 & 0xFFFFu);
    const uint32_t lo = (p00 & 0xFFFFu) | (mid << 16);
    const uint32_t hi = p11 + (p01 >> 16) + (p10 >> 16) + (mid >> 16) + a_lo * b_hi + a_hi * b_lo;
    return (static_cast<uint64_t>(hi) << 32) | lo;
}

uint64_t __ashldi3(uint64_t a, int b) {
    if (b == 0) return a;
    const uint32_t lo = static_cast<uint32_t>(a);
    const uint32_t hi = static_cast<uint32_t>(a >> 32);
    if (b >= 32) return static_cast<uint64_t>(lo << (b - 32)) << 32;
    return (static_cast<uint64_t>((hi << b) | (lo >> (32 - b))) << 32) | (lo << b);
}

uint64_t __lshrdi3(uint64_t a, int b) {
    if (b == 0) return a;
    const uint32_t lo = static_cast<uint32_t>(a);
    const uint32_t hi = static_cast<uint32_t>(a >> 32);
    if (b >= 32) return hi >> (b - 32);
    return (static_cast<uint64_t>(hi >> b) << 32) | ((lo >> b) | (hi << (32 - b)));
}

int64_t __ashrdi3(int64_t a, int b) {
    if (b == 0) return a;
    const uint32_t lo = static_cast<uint32_t>(static_cast<uint64_t>(a));
    const int32_t  hi = static_cast<int32_t>(static_cast<uint64_t>(a) >> 32);
    if (b >= 32) {
        const uint32_t rlo = static_cast<uint32_t>(hi >> (b - 32));
        const uint32_t rhi = (hi < 0) ? 0xFFFFFFFFu : 0u;
        return static_cast<int64_t>((static_cast<uint64_t>(rhi) << 32) | rlo);
    }
    const uint32_t rhi = static_cast<uint32_t>(hi >> b);
    const uint32_t rlo = (lo >> b) | (static_cast<uint32_t>(hi) << (32 - b));
    return static_cast<int64_t>((static_cast<uint64_t>(rhi) << 32) | rlo);
}

int __cmpdi2(int64_t a, int64_t b) { return a < b ? 0 : (a > b ? 2 : 1); }
int __ucmpdi2(uint64_t a, uint64_t b) { return a < b ? 0 : (a > b ? 2 : 1); }

int __popcountsi2(uint32_t x) {
    x -= (x >> 1) & 0x55555555u;
    x = (x & 0x33333333u) + ((x >> 2) & 0x33333333u);
    return static_cast<int>((((x + (x >> 4)) & 0x0F0F0F0Fu) * 0x01010101u) >> 24);
}
int __popcountdi2(uint64_t x) {
    return __popcountsi2(static_cast<uint32_t>(x)) + __popcountsi2(static_cast<uint32_t>(x >> 32));
}

} // extern "C"
