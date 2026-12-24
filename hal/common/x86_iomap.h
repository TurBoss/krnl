// Per-address-space port grants for the TSS I/O permission bitmap (SDM 1, 19.5.2)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Each CPU's TSS holds two bitmaps: the one of task_grant_io, and one for single ranges.
// An address space with range grants keeps its own 8 KiB bitmap; a CPU copies only the
// byte span with grants into its TSS, and only when another space or a newer state comes.

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "hal/hal.h"

namespace hal::x86 {

constexpr size_t kIoMapBytes = 8192;
constexpr size_t kIoMapPage = 4096;

struct IoMapPages {
    uintptr_t (*to_virt)(PhysAddr pa);
    PhysAddr (*alloc)();
    void (*free)(PhysAddr pa);
};

inline uint32_t io_map_next_gen() {
    static uint32_t gen = 0;
    return __atomic_add_fetch(&gen, 1, __ATOMIC_RELAXED);
}

inline bool& io_map_lock() {
    static bool lock = false;
    return lock;
}

struct IoMapGuard {
    IoMapGuard() {
        while (__atomic_test_and_set(&io_map_lock(), __ATOMIC_ACQUIRE))
            while (__atomic_load_n(&io_map_lock(), __ATOMIC_RELAXED)) {}
    }
    ~IoMapGuard() { __atomic_clear(&io_map_lock(), __ATOMIC_RELEASE); }
};

inline void io_map_set(uint8_t* const* half, uint32_t port, uint32_t len, bool deny) {
    for (uint32_t p = port; p < port + len; ++p) {
        uint8_t& b = half[(p >> 3) / kIoMapPage][(p >> 3) % kIoMapPage];
        const uint8_t bit = static_cast<uint8_t>(1u << (p & 7u));
        b = deny ? static_cast<uint8_t>(b | bit) : static_cast<uint8_t>(b & ~bit);
    }
}

// Range grants of one address space; zeroed state means none.
struct IoGrant {
    PhysAddr page[2];
    uint32_t lo, hi; // bytes [lo, hi) of the bitmap may allow ports
    uint32_t gen;

    bool any() const { return hi > lo; }

    uint8_t* half(const IoMapPages& m, size_t i) const { return reinterpret_cast<uint8_t*>(m.to_virt(page[i])); }

    // Callers hold IoMapGuard. Ports that full_map denies (PIC, PIT, CMOS, PCI configuration) are never granted.
    bool allow(const IoMapPages& m, const uint8_t* full_map, uint32_t port, uint32_t len) {
        if (len == 0 || port >= 0x10000u || len > 0x10000u - port) return false;
        for (uint32_t p = port; p < port + len; ++p)
            if (full_map[p >> 3] & (1u << (p & 7u))) return false;
        if (!page[0]) {
            const PhysAddr a = m.alloc(), b = a ? m.alloc() : 0;
            if (!b || !m.to_virt(a) || !m.to_virt(b)) {
                if (a) m.free(a);
                if (b) m.free(b);
                return false;
            }
            page[0] = a, page[1] = b;
            for (size_t i = 0; i < 2; ++i) __builtin_memset(half(m, i), 0xFF, kIoMapPage);
        }
        uint8_t* h[2] = {half(m, 0), half(m, 1)};
        io_map_set(h, port, len, false);
        const uint32_t first = port >> 3, last = ((port + len - 1u) >> 3) + 1u;
        if (!any()) lo = first, hi = last;
        lo = first < lo ? first : lo;
        hi = last > hi ? last : hi;
        __atomic_store_n(&gen, io_map_next_gen(), __ATOMIC_RELEASE);
        return true;
    }

    void revoke(const IoMapPages& m, uint32_t port, uint32_t len) {
        if (len == 0 || port >= 0x10000u || len > 0x10000u - port) return;
        if (!page[0]) return;
        uint8_t* h[2] = {half(m, 0), half(m, 1)};
        io_map_set(h, port, len, true);
        while (lo < hi && h[lo / kIoMapPage][lo % kIoMapPage] == 0xFFu) ++lo;
        while (hi > lo && h[(hi - 1u) / kIoMapPage][(hi - 1u) % kIoMapPage] == 0xFFu) --hi;
        if (lo == hi) lo = hi = 0;
        __atomic_store_n(&gen, io_map_next_gen(), __ATOMIC_RELEASE);
    }

    void release(const IoMapPages& m) {
        for (PhysAddr& p : page) {
            if (p) m.free(p);
            p = 0;
        }
        lo = hi = 0;
        gen = 0;
    }
};

// The range bitmap in one CPU's TSS: whose state it holds and which bytes may allow ports.
struct IoLoaded {
    AspaceId aspace;
    uint32_t gen;
    uint32_t lo, hi;

    void load(const IoMapPages& m, uint8_t* tss_map, AspaceId id, const IoGrant& g) {
        if (aspace == id && gen == __atomic_load_n(&g.gen, __ATOMIC_ACQUIRE)) return;
        IoMapGuard guard;
        if (hi > lo) __builtin_memset(tss_map + lo, 0xFF, hi - lo);
        for (uint32_t b = g.lo; b < g.hi; ++b) tss_map[b] = g.half(m, b / kIoMapPage)[b % kIoMapPage];
        aspace = id, gen = g.gen, lo = g.lo, hi = g.hi;
    }

    // Under IoMapGuard: a CPU running the space reads the bitmap at each IN or OUT, so this takes effect at once.
    void revoke(uint8_t* tss_map, AspaceId id, uint32_t port, uint32_t len) {
        if (aspace != id || len == 0 || port >= 0x10000u || len > 0x10000u - port) return;
        for (uint32_t p = port; p < port + len; ++p) tss_map[p >> 3] |= static_cast<uint8_t>(1u << (p & 7u));
    }
};

} // namespace hal::x86
