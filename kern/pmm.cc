// Dynamically-sized bitmap physical page-frame allocator with per-CPU order-0 caches
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "pmm.h"

namespace kern {

void Pmm::lock() const {
    lock_.lock();
}

void Pmm::unlock() const {
    lock_.unlock();
}

hal::CpuId Pmm::current_cpu_idx() const {
    if (!cpu_id_fn_) return 0u;
    const hal::CpuId id = cpu_id_fn_();
    return (id < mag_count_) ? id : 0u;
}

bool Pmm::is_free(size_t idx) const {
    return bitmap_ != nullptr && (bitmap_[idx / 32] & (1u << (idx % 32))) != 0;
}

void Pmm::set_free(size_t idx) {
    bitmap_[idx / 32] |= (1u << (idx % 32));
}

void Pmm::set_used(size_t idx) {
    bitmap_[idx / 32] &= ~(1u << (idx % 32));
}

size_t Pmm::cached_pages() const {
    size_t total = 0;
    for (size_t c = 0; c < mag_count_; ++c) {
        total += __atomic_load_n(&mags_[c].count, __ATOMIC_RELAXED);
    }
    return total;
}

void Pmm::init(const hal::MemRegion* regions, uint32_t count, uintptr_t phys_direct_base, uint32_t cpus) {
    base_addr_ = 0;
    managed_pages_ = 0;
    free_pages_ = 0;
    next_hint_ = 0;
    total_usable_bytes_ = 0;
    bitmap_ = nullptr;
    refcnt_ = nullptr;
    lock_.reset();
    mags_ = nullptr;
    mag_count_ = 0;

    // Pass 1: discover usable physical address span.
    bool found = false;
    hal::PhysAddr max_end = 0;
    for (uint32_t i = 0; i < count; ++i) {
        if (regions[i].kind != hal::kMemUsable || regions[i].size < kPageSize) continue;
        total_usable_bytes_ += regions[i].size;
        const hal::PhysAddr start = (regions[i].base + kPageSize - 1) & ~static_cast<hal::PhysAddr>(kPageSize - 1);
        const hal::PhysAddr end   = (regions[i].base + regions[i].size) & ~static_cast<hal::PhysAddr>(kPageSize - 1);
        if (end <= start) continue;
        if (!found || start < base_addr_) {
            base_addr_ = start;
            found = true;
        }
        if (end > max_end) max_end = end;
    }
    if (!found || max_end <= base_addr_) return;

    const uint64_t span_pages64 = (max_end - base_addr_) >> kPageShift;
    const size_t cap_pages = static_cast<size_t>(span_pages64);
    const size_t bitmap_words = (cap_pages + 31) / 32;
    const size_t bitmap_bytes = bitmap_words * sizeof(uint32_t);
    const size_t refcnt_bytes = cap_pages * sizeof(uint32_t);
    const size_t mags_off = (bitmap_bytes + refcnt_bytes + alignof(PerCpuMag) - 1) & ~(alignof(PerCpuMag) - 1);
    const size_t meta_bytes = (mags_off + cpus * sizeof(PerCpuMag) + kPageSize - 1) & ~(kPageSize - 1);

    // Pass 2: carve metadata storage from the first usable region that fits.
    hal::PhysAddr meta_pa = 0;
    bool have_meta = false;
    for (uint32_t i = 0; i < count; ++i) {
        if (regions[i].kind != hal::kMemUsable || regions[i].size < meta_bytes) continue;
        const hal::PhysAddr start = (regions[i].base + kPageSize - 1) & ~static_cast<hal::PhysAddr>(kPageSize - 1);
        const hal::PhysAddr end   = (regions[i].base + regions[i].size) & ~static_cast<hal::PhysAddr>(kPageSize - 1);
        if (end > start && (end - start) >= meta_bytes) {
            meta_pa = start;
            have_meta = true;
            break;
        }
    }
    if (!have_meta) return;

    const uintptr_t meta_va = phys_direct_base + static_cast<uintptr_t>(meta_pa);
    bitmap_ = reinterpret_cast<uint32_t*>(meta_va);
    refcnt_ = reinterpret_cast<uint32_t*>(meta_va + bitmap_bytes);
    for (size_t i = 0; i < bitmap_words; ++i) bitmap_[i] = 0;
    for (size_t i = 0; i < cap_pages; ++i) refcnt_[i] = 0;
    mags_ = reinterpret_cast<PerCpuMag*>(meta_va + mags_off);
    for (uint32_t c = 0; c < cpus; ++c) {
        mags_[c].lock.reset();
        mags_[c].count = 0;
    }
    mag_count_ = cpus;

    // Pass 3: populate free bitmap, excluding the metadata pages themselves.
    const hal::PhysAddr meta_end = meta_pa + meta_bytes;
    for (uint32_t i = 0; i < count; ++i) {
        if (regions[i].kind != hal::kMemUsable || regions[i].size < kPageSize) continue;
        const hal::PhysAddr start = (regions[i].base + kPageSize - 1) & ~static_cast<hal::PhysAddr>(kPageSize - 1);
        const hal::PhysAddr end   = (regions[i].base + regions[i].size) & ~static_cast<hal::PhysAddr>(kPageSize - 1);
        if (end <= start || start < base_addr_) continue;
        for (hal::PhysAddr p = start; p < end; p += kPageSize) {
            if (p >= meta_pa && p < meta_end) continue;
            const uint64_t idx64 = (p - base_addr_) >> kPageShift;
            if (idx64 >= cap_pages) break;
            const size_t idx = static_cast<size_t>(idx64);
            if (!is_free(idx)) {
                set_free(idx);
                ++free_pages_;
                if (idx + 1 > managed_pages_) managed_pages_ = idx + 1;
            }
        }
    }
}

size_t Pmm::alloc_batch_locked(hal::PhysAddr* out, size_t max_count) {
    if (!bitmap_ || max_count == 0) return 0;
    const size_t nwords = (managed_pages_ + 31) / 32;
    if (nwords == 0) return 0;
    size_t got = 0;
    size_t start = (next_hint_ < nwords) ? next_hint_ : 0;
    for (size_t pass = 0; pass < nwords && got < max_count; ++pass) {
        const size_t w = (start + pass < nwords) ? (start + pass) : (start + pass - nwords);
        uint32_t bits = bitmap_[w];
        while (bits != 0 && got < max_count) {
            const size_t b = static_cast<size_t>(__builtin_ctz(bits));
            bits &= bits - 1u;
            const size_t idx = w * 32 + b;
            if (idx >= managed_pages_) break;
            set_used(idx);
            __atomic_store_n(&refcnt_[idx], 0u, __ATOMIC_RELAXED);
            next_hint_ = w;
            out[got++] = base_addr_ + static_cast<hal::PhysAddr>(idx) * kPageSize;
        }
    }
    return got;
}

void Pmm::free_batch_locked(const hal::PhysAddr* pages, size_t count) {
    if (!bitmap_) return;
    for (size_t i = 0; i < count; ++i) {
        const hal::PhysAddr pa = pages[i];
        if (pa < base_addr_ || (pa & (kPageSize - 1)) != 0) continue;
        const uint64_t idx64 = (pa - base_addr_) >> kPageShift;
        if (idx64 >= managed_pages_) continue;
        const size_t idx = static_cast<size_t>(idx64);
        if (!is_free(idx)) {
            set_free(idx);
            const size_t w = idx / 32;
            if (w < next_hint_) next_hint_ = w;
        }
    }
}

void Pmm::drain_per_cpu_caches() {
    hal::PhysAddr tmp[kPerCpuMagCap];
    for (size_t c = 0; c < mag_count_; ++c) {
        size_t n = 0;
        mags_[c].lock.lock();
        n = mags_[c].count;
        for (size_t i = 0; i < n; ++i) tmp[i] = mags_[c].pages[i];
        mags_[c].count = 0;
        mags_[c].lock.unlock();
        if (n > 0) {
            lock();
            free_batch_locked(tmp, n);
            unlock();
        }
    }
}

hal::PhysAddr Pmm::alloc_page() {
    if (!bitmap_) return 0;
    const hal::CpuId cpu = current_cpu_idx();
    PerCpuMag& mag = mags_[cpu];

    // Fast path: pop from this CPU's order-0 magazine without touching global Pmm::lock_.
    mag.lock.lock();
    if (mag.count > 0) {
        const hal::PhysAddr pa = mag.pages[--mag.count];
        mag.lock.unlock();
        const size_t idx = static_cast<size_t>((pa - base_addr_) >> kPageShift);
        __atomic_store_n(&refcnt_[idx], 1u, __ATOMIC_RELEASE);
        __atomic_fetch_sub(&free_pages_, 1u, __ATOMIC_RELAXED);
        return pa;
    }
    mag.lock.unlock();

    // Slow path: refill a batch from the global bitmap.
    hal::PhysAddr batch[kPerCpuBatch];
    lock();
    size_t got = alloc_batch_locked(batch, kPerCpuBatch);
    unlock();
    if (got == 0) {
        // Global bitmap exhausted; reclaim pages cached on other CPUs and retry once.
        drain_per_cpu_caches();
        lock();
        got = alloc_batch_locked(batch, kPerCpuBatch);
        unlock();
        if (got == 0) return 0;
    }

    const hal::PhysAddr ret = batch[0];
    const size_t ret_idx = static_cast<size_t>((ret - base_addr_) >> kPageShift);
    __atomic_store_n(&refcnt_[ret_idx], 1u, __ATOMIC_RELEASE);
    __atomic_fetch_sub(&free_pages_, 1u, __ATOMIC_RELAXED);

    if (got > 1) {
        hal::PhysAddr overflow[kPerCpuBatch];
        size_t ov = 0;
        mag.lock.lock();
        for (size_t i = 1; i < got; ++i) {
            if (mag.count < kPerCpuMagCap) {
                mag.pages[mag.count++] = batch[i];
            } else {
                overflow[ov++] = batch[i];
            }
        }
        mag.lock.unlock();
        if (ov > 0) {
            lock();
            free_batch_locked(overflow, ov);
            unlock();
        }
    }
    return ret;
}

hal::PhysAddr Pmm::alloc_contiguous_locked(size_t num_pages) {
    if (!bitmap_ || num_pages > managed_pages_) return 0;
    // First fit; whole free or used bitmap words are consumed 32 pages at a time.
    size_t run = 0, start = 0, idx = 0;
    while (idx < managed_pages_) {
        const uint32_t w = bitmap_[idx / 32];
        if ((idx & 31u) == 0 && idx + 32u <= managed_pages_ && (w == 0u || w == ~0u)) {
            if (w == 0u) {
                run = 0;
            } else {
                if (run == 0) start = idx;
                run += 32;
            }
            idx += 32;
        } else {
            if (is_free(idx)) {
                if (run == 0) start = idx;
                ++run;
            } else {
                run = 0;
            }
            ++idx;
        }
        if (run >= num_pages) {
            for (size_t k = 0; k < num_pages; ++k) {
                set_used(start + k);
                __atomic_store_n(&refcnt_[start + k], 1u, __ATOMIC_RELEASE);
            }
            __atomic_fetch_sub(&free_pages_, num_pages, __ATOMIC_RELAXED);
            return base_addr_ + static_cast<hal::PhysAddr>(start) * kPageSize;
        }
    }
    return 0;
}

hal::PhysAddr Pmm::alloc_contiguous(size_t num_pages) {
    if (num_pages == 0) return 0;
    if (num_pages == 1) return alloc_page();
    lock();
    hal::PhysAddr pa = alloc_contiguous_locked(num_pages);
    unlock();
    if (pa == 0) {
        drain_per_cpu_caches();
        lock();
        pa = alloc_contiguous_locked(num_pages);
        unlock();
    }
    return pa;
}

hal::PhysAddr Pmm::alloc_contiguous_below_locked(size_t num_pages, hal::PhysAddr max_pa, size_t boundary) {
    if (!bitmap_ || num_pages > managed_pages_) return 0;
    const size_t total_bytes = num_pages * kPageSize;
    size_t run = 0, start = 0;
    for (size_t idx = 0; idx < managed_pages_; ) {
        const hal::PhysAddr pa = base_addr_ + static_cast<hal::PhysAddr>(idx) * kPageSize;
        if (pa + kPageSize > max_pa) break;
        if (bitmap_[idx / 32] == 0u) {
            idx = (idx & ~size_t(31u)) + 32u;
            run = 0;
            continue;
        }
        if (is_free(idx)) {
            if (run == 0) start = idx;
            ++run;
            if (run == num_pages) {
                const hal::PhysAddr s_pa = base_addr_ + static_cast<hal::PhysAddr>(start) * kPageSize;
                const hal::PhysAddr bmask = static_cast<hal::PhysAddr>(boundary - 1u);
                const bool crosses = (boundary > 0u) && ((boundary & (boundary - 1u)) == 0u) &&
                    ((s_pa & ~bmask) != ((s_pa + total_bytes - 1u) & ~bmask));
                if (crosses) {
                    // Slide window forward by 1 page to avoid crossing the ISA DMA boundary.
                    ++start;
                    --run;
                    ++idx;
                    continue;
                }
                for (size_t k = 0; k < num_pages; ++k) {
                    set_used(start + k);
                    __atomic_store_n(&refcnt_[start + k], 1u, __ATOMIC_RELEASE);
                }
                __atomic_fetch_sub(&free_pages_, num_pages, __ATOMIC_RELAXED);
                return s_pa;
            }
        } else {
            run = 0;
        }
        ++idx;
    }
    return 0;
}

hal::PhysAddr Pmm::alloc_contiguous_below(size_t num_pages, hal::PhysAddr max_pa, size_t boundary) {
    if (num_pages == 0) return 0;
    lock();
    hal::PhysAddr pa = alloc_contiguous_below_locked(num_pages, max_pa, boundary);
    unlock();
    if (pa == 0) {
        drain_per_cpu_caches();
        lock();
        pa = alloc_contiguous_below_locked(num_pages, max_pa, boundary);
        unlock();
    }
    return pa;
}

void Pmm::free_contiguous(hal::PhysAddr pa, size_t num_pages) {
    for (size_t i = 0; i < num_pages; ++i) {
        free_page(pa + static_cast<hal::PhysAddr>(i) * kPageSize);
    }
}

bool Pmm::retain_page(hal::PhysAddr pa) {
    if (!bitmap_ || pa < base_addr_ || (pa & (kPageSize - 1)) != 0) return false;
    const uint64_t idx64 = (pa - base_addr_) >> kPageShift;
    if (idx64 >= managed_pages_) return false;
    const size_t idx = static_cast<size_t>(idx64);
    uint32_t rc = __atomic_load_n(&refcnt_[idx], __ATOMIC_ACQUIRE);
    for (;;) {
        if (rc == 0 || rc >= 65535u) return false;
        if (__atomic_compare_exchange_n(&refcnt_[idx], &rc, rc + 1u, false,
                                        __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            return true;
        }
    }
}

uint16_t Pmm::ref_count(hal::PhysAddr pa) const {
    if (!bitmap_ || pa < base_addr_ || (pa & (kPageSize - 1)) != 0) return 0;
    const uint64_t idx64 = (pa - base_addr_) >> kPageShift;
    if (idx64 >= managed_pages_) return 0;
    const uint32_t rc = __atomic_load_n(&refcnt_[static_cast<size_t>(idx64)], __ATOMIC_ACQUIRE);
    return (rc > 65535u) ? 65535u : static_cast<uint16_t>(rc);
}

void Pmm::free_page(hal::PhysAddr pa) {
    if (!bitmap_ || pa < base_addr_ || (pa & (kPageSize - 1)) != 0) return;
    const uint64_t idx64 = (pa - base_addr_) >> kPageShift;
    if (idx64 >= managed_pages_) return;
    const size_t idx = static_cast<size_t>(idx64);

    // Lock-free atomic refcount decrement; only recycle the page when 1 -> 0.
    uint32_t rc = __atomic_load_n(&refcnt_[idx], __ATOMIC_ACQUIRE);
    for (;;) {
        if (rc == 0) return;
        if (__atomic_compare_exchange_n(&refcnt_[idx], &rc, rc - 1u, false,
                                        __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            break;
        }
    }
    if (rc > 1) return;

    const hal::CpuId cpu = current_cpu_idx();
    PerCpuMag& mag = mags_[cpu];

    // Fast path: push to this CPU's order-0 magazine without touching global Pmm::lock_.
    mag.lock.lock();
    if (mag.count < kPerCpuMagCap) {
        mag.pages[mag.count++] = pa;
        mag.lock.unlock();
        __atomic_fetch_add(&free_pages_, 1u, __ATOMIC_RELAXED);
        return;
    }

    // Magazine full: spill half + pa back to the global bitmap under Pmm::lock_.
    hal::PhysAddr spill[kPerCpuBatch + 1];
    size_t n = 0;
    while (n < kPerCpuBatch && mag.count > 0) {
        spill[n++] = mag.pages[--mag.count];
    }
    mag.lock.unlock();
    spill[n++] = pa;

    lock();
    free_batch_locked(spill, n);
    unlock();
    __atomic_fetch_add(&free_pages_, 1u, __ATOMIC_RELAXED);
}

} // namespace kern
