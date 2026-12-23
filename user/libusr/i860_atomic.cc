// Intel i860 64-bit atomic helpers: the compiler has 8, 16 and 32 bit ones as lock/unlock sequences
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include <stddef.h>
#include <stdint.h>

namespace {
volatile uint32_t g_atomic_lock = 0;

inline void lock() {
    while (__atomic_exchange_n(&g_atomic_lock, 1u, __ATOMIC_ACQUIRE)) {}
}

inline void unlock() { __atomic_store_n(&g_atomic_lock, 0u, __ATOMIC_RELEASE); }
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

} // extern "C"
