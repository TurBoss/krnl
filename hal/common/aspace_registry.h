// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Address-space ID registry shared by the HALs: IDs are handed out lowest-free and
// their per-HAL records live in pages taken from the kernel's page-table allocator,
// so the number of address spaces is bounded only by memory and, where IDs double
// as hardware TLB tags (ASID, PCID, context), by the tag width the HAL reports.
// alloc and release may run concurrently on several CPUs; get is lock-free because
// directory and leaf pages are only ever added and are published with release stores.
#pragma once

#include "hal/hal.h"

namespace hal {

template <typename Rec>
class AspaceRegistry {
public:
    // Returns 0 for physical pages the kernel cannot reach.
    using ToVirt = uintptr_t (*)(PhysAddr);

    // max_ids == 0: no hardware tag limit.
    void init(const KernelCallbacks* cb, ToVirt to_virt, uint32_t max_ids) {
        cb_ = cb;
        to_virt_ = to_virt;
        max_ids_ = max_ids;
    }

    uint32_t max_ids() const { return max_ids_; }

    // Returns a fresh ID with a zeroed record, or kInvalidAspace when tags or memory run out.
    AspaceId alloc() {
        Guard g(lock_);
        for (uint32_t idx = hint_;; ++idx) {
            if (max_ids_ != 0 && idx >= max_ids_) return kInvalidAspace;
            Slot* s = slot(idx, true);
            if (!s) return kInvalidAspace;
            if (s->used) continue;
            s->rec = Rec{};
            __atomic_store_n(&s->used, 1u, __ATOMIC_RELEASE);
            hint_ = idx + 1;
            return static_cast<AspaceId>(idx + 1);
        }
    }

    void release(AspaceId id) {
        Guard g(lock_);
        Slot* s = id ? slot(id - 1, false) : nullptr;
        if (!s || !s->used) return;
        __atomic_store_n(&s->used, 0u, __ATOMIC_RELEASE);
        if (id - 1 < hint_) hint_ = id - 1;
    }

    Rec* get(AspaceId id) {
        Slot* s = id ? slot(id - 1, false) : nullptr;
        return (s && __atomic_load_n(&s->used, __ATOMIC_ACQUIRE)) ? &s->rec : nullptr;
    }

    // Calls f(id, rec) for every live address space.
    template <typename F>
    void for_each(F f) {
        uint32_t base = 0;
        for (uintptr_t d = load(dir_); d; d = load(as_dir(d)->next)) {
            Dir* dir = as_dir(d);
            for (size_t l = 0; l < kDirSlots; ++l, base += kPerLeaf) {
                const uintptr_t lp = load(dir->leaf[l]);
                if (!lp) continue;
                Slot* leaf = reinterpret_cast<Slot*>(lp);
                for (size_t i = 0; i < kPerLeaf; ++i)
                    if (__atomic_load_n(&leaf[i].used, __ATOMIC_ACQUIRE))
                        f(static_cast<AspaceId>(base + i + 1), leaf[i].rec);
            }
        }
    }

private:
    static constexpr size_t kPage = 4096;
    struct Slot {
        Rec rec;
        uint32_t used;
    };
    static constexpr size_t kPerLeaf = kPage / sizeof(Slot);
    // Pages are linked by kernel pointer: they are never freed, and word-sized links stay atomic on 32-bit HALs.
    static constexpr size_t kDirSlots = kPage / sizeof(uintptr_t) - 1;
    struct Dir {
        uintptr_t leaf[kDirSlots];
        uintptr_t next;
    };
    static_assert(sizeof(Dir) <= kPage && kPerLeaf > 0, "registry page layout");

    struct Guard {
        explicit Guard(bool& l) : l_(l) {
            while (__atomic_test_and_set(&l_, __ATOMIC_ACQUIRE))
                while (__atomic_load_n(&l_, __ATOMIC_RELAXED)) {}
        }
        ~Guard() { __atomic_clear(&l_, __ATOMIC_RELEASE); }
        bool& l_;
    };

    static uintptr_t load(const uintptr_t& p) { return __atomic_load_n(&p, __ATOMIC_ACQUIRE); }

    static Dir* as_dir(uintptr_t p) { return reinterpret_cast<Dir*>(p); }

    uintptr_t zeroed_page() {
        if (!cb_ || !cb_->alloc_pt_page) return 0;
        const PhysAddr pa = cb_->alloc_pt_page();
        if (!pa) return 0;
        auto* p = reinterpret_cast<uint8_t*>(to_virt_(pa));
        if (!p) { // outside the HAL's kernel mapping
            if (cb_->free_pt_page) cb_->free_pt_page(pa);
            return 0;
        }
        for (size_t i = 0; i < kPage; ++i) p[i] = 0;
        return reinterpret_cast<uintptr_t>(p);
    }

    // Returns the page behind link, adding a zeroed one when grow is set (callers then hold lock_).
    uintptr_t page_at(uintptr_t& link, bool grow) {
        uintptr_t p = load(link);
        if (p || !grow) return p;
        if ((p = zeroed_page())) __atomic_store_n(&link, p, __ATOMIC_RELEASE);
        return p;
    }

    Slot* slot(uint32_t idx, bool grow) {
        size_t leaf_no = idx / kPerLeaf;
        uintptr_t* link = &dir_;
        for (;;) {
            const uintptr_t dp = page_at(*link, grow);
            if (!dp) return nullptr;
            Dir* dir = as_dir(dp);
            if (leaf_no < kDirSlots) {
                const uintptr_t lp = page_at(dir->leaf[leaf_no], grow);
                return lp ? reinterpret_cast<Slot*>(lp) + idx % kPerLeaf : nullptr;
            }
            leaf_no -= kDirSlots;
            link = &dir->next;
        }
    }

    const KernelCallbacks* cb_ = nullptr;
    ToVirt to_virt_ = nullptr;
    uintptr_t dir_ = 0;
    uint32_t max_ids_ = 0, hint_ = 0;
    bool lock_ = false;
};

} // namespace hal
