// Boot-time memory and per-CPU records shared by the HALs
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// CPU ids are dense: 0 is the boot CPU, the others follow the firmware's order. Records are sized by the
// CPU count found at boot and taken from the memory map before the kernel sees it.
#pragma once

#include "hal/hal.h"

namespace hal {

// Takes zeroed pages from the end of the largest usable region below limit; nullptr when none fits.
inline void* boot_alloc(MemRegion* regions, uint32_t count, size_t bytes, uint64_t limit, size_t page = 4096) {
    const uint64_t size = (static_cast<uint64_t>(bytes) + page - 1u) & ~static_cast<uint64_t>(page - 1u);
    MemRegion* best = nullptr;
    for (uint32_t i = 0; i < count; ++i) {
        MemRegion& r = regions[i];
        if (r.kind != kMemUsable || r.base + r.size > limit || r.size < size + 2u * page) continue;
        if (!best || r.size > best->size) best = &r;
    }
    if (!best || size == 0) return nullptr;
    const uint64_t end = (best->base + best->size) & ~static_cast<uint64_t>(page - 1u);
    const uint64_t pa = end - size;
    best->size = pa - best->base;
    auto* p = reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(pa));
    for (uint64_t i = 0; i < size; ++i) p[i] = 0;
    return p;
}

// Removes [base, base + size) from the usable regions, splitting the one around it if there is a free slot.
inline void boot_reserve(MemRegion* regions, uint32_t& count, uint64_t base, uint64_t size, size_t page = 4096) {
    const uint64_t lo = base & ~static_cast<uint64_t>(page - 1u);
    const uint64_t hi = (base + size + page - 1u) & ~static_cast<uint64_t>(page - 1u);
    for (uint32_t i = 0, n = count; i < n; ++i) {
        MemRegion& r = regions[i];
        const uint64_t end = r.base + r.size;
        if (r.kind != kMemUsable || lo >= end || hi <= r.base) continue;
        if (hi < end && lo <= r.base) {
            r.base = hi;
            r.size = end - hi;
            continue;
        }
        r.size = lo > r.base ? lo - r.base : 0;
        if (hi < end && count < kMaxMemRegions) {
            regions[count++] = MemRegion{.base = hi, .size = end - hi, .kind = kMemUsable, .reserved = 0};
        }
    }
}

// One T per CPU: the boot CPU's is static, the rest is one block from boot_alloc.
template <typename T>
class PerCpu {
public:
    T& operator[](CpuId cpu) { return cpu == 0 ? boot_ : more_[cpu - 1u]; }
    uint32_t count() const { return count_; }
    bool has(CpuId cpu) const { return cpu < count_; }

    // Grows to n CPUs; init(cpu, record) runs for each new, zeroed record.
    template <typename Init>
    bool grow(uint32_t n, MemRegion* regions, uint32_t region_count, uint64_t limit, Init init) {
        if (n <= 1u || count_ != 1u) return n <= count_;
        void* p = boot_alloc(regions, region_count, sizeof(T) * static_cast<size_t>(n - 1u), limit);
        if (!p) return false;
        more_ = static_cast<T*>(p);
        for (uint32_t c = 1; c < n; ++c) init(c, more_[c - 1u]);
        count_ = n;
        return true;
    }

private:
    T boot_{};
    T* more_ = nullptr;
    uint32_t count_ = 1;
};

// Stale-entry tracking for tagged TLBs: every change of an address space takes a new global generation,
// and a CPU must flush a tag unless it already flushed that generation. Slots are shared between tags:
// generations are unique, so a collision only costs a flush.
class TlbGenerations {
public:
    static uint64_t next() { return __atomic_add_fetch(&g_next_, 1u, __ATOMIC_ACQ_REL); }
    // True when the CPU must flush the tag; gen is the address space's current generation.
    bool take(AspaceId id, uint64_t gen) {
        uint64_t& s = seen_[id % kSlots];
        if (s == gen) return false;
        s = gen;
        return true;
    }
    // The calling CPU invalidated the changed page itself: prev -> gen needs no flush here.
    void advance(AspaceId id, uint64_t prev, uint64_t gen) {
        uint64_t& s = seen_[id % kSlots];
        if (s == prev) s = gen;
    }

private:
    static constexpr size_t kSlots = 64;
    static inline uint64_t g_next_ = 0;
    uint64_t seen_[kSlots]{};
};

} // namespace hal
