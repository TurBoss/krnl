// SPARCv8 (32-bit) libatomic helpers (SPARCv8 lacks CAS; uses ldstub lock for RMW)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include <stddef.h>
#include <stdint.h>

namespace {
volatile uint8_t g_atomic_lock = 0;

inline void lock() {
    uint8_t v = 0;
    do {
        asm volatile("ldstub [%1], %0" : "=r"(v) : "r"(&g_atomic_lock) : "memory");
    } while (v != 0);
}

inline void unlock() {
    asm volatile("stbar" ::: "memory");
    g_atomic_lock = 0;
}
} // namespace

extern "C" {

uint8_t __atomic_load_1(const volatile void* p, int) {
    const uint8_t v = *static_cast<const volatile uint8_t*>(p);
    asm volatile("" ::: "memory");
    return v;
}
uint16_t __atomic_load_2(const volatile void* p, int) {
    const uint16_t v = *static_cast<const volatile uint16_t*>(p);
    asm volatile("" ::: "memory");
    return v;
}
uint32_t __atomic_load_4(const volatile void* p, int) {
    const uint32_t v = *static_cast<const volatile uint32_t*>(p);
    asm volatile("" ::: "memory");
    return v;
}
uint64_t __atomic_load_8(const volatile void* p, int) {
    lock();
    const uint64_t v = *static_cast<const volatile uint64_t*>(p);
    unlock();
    return v;
}

void __atomic_store_1(volatile void* p, uint8_t v, int) {
    asm volatile("stbar" ::: "memory");
    *static_cast<volatile uint8_t*>(p) = v;
    asm volatile("stbar" ::: "memory");
}
void __atomic_store_2(volatile void* p, uint16_t v, int) {
    asm volatile("stbar" ::: "memory");
    *static_cast<volatile uint16_t*>(p) = v;
    asm volatile("stbar" ::: "memory");
}
void __atomic_store_4(volatile void* p, uint32_t v, int) {
    asm volatile("stbar" ::: "memory");
    *static_cast<volatile uint32_t*>(p) = v;
    asm volatile("stbar" ::: "memory");
}
void __atomic_store_8(volatile void* p, uint64_t v, int) {
    lock();
    *static_cast<volatile uint64_t*>(p) = v;
    unlock();
}

uint32_t __atomic_exchange_4(volatile void* p, uint32_t v, int) {
    asm volatile("swap [%1], %0" : "+r"(v) : "r"(p) : "memory");
    return v;
}
uint8_t __atomic_exchange_1(volatile void* p, uint8_t v, int) {
    lock();
    const uint8_t old = *static_cast<volatile uint8_t*>(p);
    *static_cast<volatile uint8_t*>(p) = v;
    unlock();
    return old;
}

bool __atomic_compare_exchange_1(volatile void* p, void* exp, uint8_t des, bool, int, int) {
    lock();
    const uint8_t cur = *static_cast<volatile uint8_t*>(p);
    auto* ep = static_cast<uint8_t*>(exp);
    const bool ok = (cur == *ep);
    if (ok) *static_cast<volatile uint8_t*>(p) = des;
    else *ep = cur;
    unlock();
    return ok;
}
bool __atomic_compare_exchange_4(volatile void* p, void* exp, uint32_t des, bool, int, int) {
    lock();
    const uint32_t cur = *static_cast<volatile uint32_t*>(p);
    auto* ep = static_cast<uint32_t*>(exp);
    const bool ok = (cur == *ep);
    if (ok) *static_cast<volatile uint32_t*>(p) = des;
    else *ep = cur;
    unlock();
    return ok;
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

uint32_t __atomic_fetch_add_4(volatile void* p, uint32_t v, int) {
    lock();
    const uint32_t old = *static_cast<volatile uint32_t*>(p);
    *static_cast<volatile uint32_t*>(p) = old + v;
    unlock();
    return old;
}
uint32_t __atomic_fetch_sub_4(volatile void* p, uint32_t v, int) {
    lock();
    const uint32_t old = *static_cast<volatile uint32_t*>(p);
    *static_cast<volatile uint32_t*>(p) = old - v;
    unlock();
    return old;
}
uint32_t __atomic_fetch_or_4(volatile void* p, uint32_t v, int) {
    lock();
    const uint32_t old = *static_cast<volatile uint32_t*>(p);
    *static_cast<volatile uint32_t*>(p) = old | v;
    unlock();
    return old;
}
uint32_t __atomic_fetch_and_4(volatile void* p, uint32_t v, int) {
    lock();
    const uint32_t old = *static_cast<volatile uint32_t*>(p);
    *static_cast<volatile uint32_t*>(p) = old & v;
    unlock();
    return old;
}
uint64_t __atomic_fetch_add_8(volatile void* p, uint64_t v, int) {
    lock();
    const uint64_t old = *static_cast<volatile uint64_t*>(p);
    *static_cast<volatile uint64_t*>(p) = old + v;
    unlock();
    return old;
}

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

} // extern "C"
