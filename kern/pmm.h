// Physical memory manager interface
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "hal/hal.h"
#include "spinlock.h"

namespace kern {

// Dynamically-sized, word-size-agnostic physical page frame allocator.
// Places its bitmap and per-page refcount table in discovered usable RAM at boot
// so static kernel BSS stays minimal while scaling to all installed memory.
class Pmm {
public:
#ifdef __sparc__
    static constexpr size_t kPageSize  = 8192;
    static constexpr size_t kPageShift = 13;
#else
    static constexpr size_t kPageSize  = 4096;
    static constexpr size_t kPageShift = 12;
#endif

    static constexpr size_t kPerCpuMagCap = 32;
    static constexpr size_t kPerCpuBatch  = kPerCpuMagCap / 2;

    void init(const hal::MemRegion* regions, uint32_t count, uintptr_t phys_direct_base = 0, uint32_t cpus = 1);
    void set_cpu_id_fn(hal::CpuId (*fn)()) { cpu_id_fn_ = fn; }
    hal::PhysAddr alloc_page();
    hal::PhysAddr alloc_contiguous(size_t num_pages);
    hal::PhysAddr alloc_contiguous_below(size_t num_pages, hal::PhysAddr max_pa, size_t boundary = 0);
    void free_contiguous(hal::PhysAddr pa, size_t num_pages);
    bool retain_page(hal::PhysAddr pa);
    uint16_t ref_count(hal::PhysAddr pa) const;
    void free_page(hal::PhysAddr pa);
    void drain_per_cpu_caches();

    uint64_t total_usable_bytes() const { return total_usable_bytes_; }
    size_t free_pages() const { return __atomic_load_n(&free_pages_, __ATOMIC_RELAXED); }
    size_t managed_pages() const { return managed_pages_; }
    size_t cached_pages() const;

private:
    struct alignas(64) PerCpuMag {
        mutable SpinLock lock{};
        size_t count = 0;
        hal::PhysAddr pages[kPerCpuMagCap]{};
    };

    void lock() const;
    void unlock() const;
    hal::CpuId current_cpu_idx() const;
    bool is_free(size_t idx) const;
    void set_free(size_t idx);
    void set_used(size_t idx);
    size_t alloc_batch_locked(hal::PhysAddr* out, size_t max_count);
    void free_batch_locked(const hal::PhysAddr* pages, size_t count);
    hal::PhysAddr alloc_contiguous_locked(size_t num_pages);
    hal::PhysAddr alloc_contiguous_below_locked(size_t num_pages, hal::PhysAddr max_pa, size_t boundary);

    hal::PhysAddr base_addr_ = 0;
    size_t managed_pages_ = 0;
    size_t free_pages_ = 0;
    size_t next_hint_ = 0;
    uint64_t total_usable_bytes_ = 0;
    uint32_t* bitmap_ = nullptr;
    uint32_t* refcnt_ = nullptr;
    hal::CpuId (*cpu_id_fn_)() = nullptr;
    mutable SpinLock lock_{};
    PerCpuMag* mags_ = nullptr; // one per CPU, behind the bitmap and the reference counts
    uint32_t mag_count_ = 0;
};

} // namespace kern
