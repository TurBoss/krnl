// Physical memory manager interface
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "hal/hal.h"

namespace kern {

// Minimal, word-size-agnostic physical page frame allocator (bitmap-backed).
// Manages up to 32768 pages (128 MiB at 4 KiB/page) in 4 KiB of static BSS.
class Pmm {
public:
#ifdef __sparc__
    static constexpr size_t kPageSize  = 8192;
    static constexpr size_t kPageShift = 13;
#else
    static constexpr size_t kPageSize  = 4096;
    static constexpr size_t kPageShift = 12;
#endif
#if __SIZEOF_POINTER__ == 8
    static constexpr size_t kMaxPages  = 131072; // Up to 512 MiB (4 KiB) / 1 GiB (8 KiB)
#else
    static constexpr size_t kMaxPages  = 32768;  // Up to 128 MiB
#endif

    void init(const hal::MemRegion* regions, uint32_t count);
    hal::PhysAddr alloc_page();
    hal::PhysAddr alloc_contiguous(size_t num_pages);
    void retain_page(hal::PhysAddr pa);
    uint16_t ref_count(hal::PhysAddr pa) const;
    void free_page(hal::PhysAddr pa);

    uint64_t total_usable_bytes() const { return total_usable_bytes_; }
    size_t free_pages() const { return free_pages_; }

private:
    bool is_free(size_t idx) const;
    void set_free(size_t idx);
    void set_used(size_t idx);

    hal::PhysAddr base_addr_ = 0;
    size_t managed_pages_ = 0;
    size_t free_pages_ = 0;
    size_t next_hint_ = 0;
    uint64_t total_usable_bytes_ = 0;
    uint32_t bitmap_[kMaxPages / 32]{};
    uint16_t refcnt_[kMaxPages]{};
};

} // namespace kern
