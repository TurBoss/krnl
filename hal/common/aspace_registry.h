// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Address-space ID registry shared by the HALs: IDs are handed out lowest-free and
// their per-HAL records live in pages taken from the kernel's page-table allocator,
// so the number of address spaces is bounded only by memory and, where IDs double
// as hardware TLB tags (ASID, PCID, context), by the tag width the HAL reports.
#pragma once

#include "hal/hal.h"

namespace hal {

template <typename Rec>
class AspaceRegistry {
public:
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
        for (uint32_t idx = hint_;; ++idx) {
            if (max_ids_ != 0 && idx >= max_ids_) return kInvalidAspace;
            Slot* s = slot(idx, true);
            if (!s) return kInvalidAspace;
            if (s->used) continue;
            s->used = 1;
            s->rec = Rec{};
            hint_ = idx + 1;
            return static_cast<AspaceId>(idx + 1);
        }
    }

    void release(AspaceId id) {
        Slot* s = id ? slot(id - 1, false) : nullptr;
        if (!s || !s->used) return;
        s->used = 0;
        if (id - 1 < hint_) hint_ = id - 1;
    }

    Rec* get(AspaceId id) {
        Slot* s = id ? slot(id - 1, false) : nullptr;
        return (s && s->used) ? &s->rec : nullptr;
    }

    // Calls f(id, rec) for every live address space.
    template <typename F>
    void for_each(F f) {
        uint32_t base = 0;
        for (uintptr_t d = dir_; d; d = as_dir(d)->next) {
            Dir* dir = as_dir(d);
            for (size_t l = 0; l < kDirSlots; ++l, base += kPerLeaf) {
                if (!dir->leaf[l]) continue;
                Slot* leaf = reinterpret_cast<Slot*>(to_virt_(dir->leaf[l]));
                for (size_t i = 0; i < kPerLeaf; ++i)
                    if (leaf[i].used) f(static_cast<AspaceId>(base + i + 1), leaf[i].rec);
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
    static constexpr size_t kDirSlots = kPage / sizeof(PhysAddr) - 1;
    struct Dir {
        PhysAddr leaf[kDirSlots];
        PhysAddr next;
    };
    static_assert(sizeof(Dir) <= kPage && kPerLeaf > 0, "registry page layout");

    Dir* as_dir(PhysAddr pa) const { return reinterpret_cast<Dir*>(to_virt_(pa)); }

    PhysAddr zeroed_page() {
        if (!cb_ || !cb_->alloc_pt_page) return 0;
        const PhysAddr pa = cb_->alloc_pt_page();
        if (!pa) return 0;
        auto* p = reinterpret_cast<uint8_t*>(to_virt_(pa));
        for (size_t i = 0; i < kPage; ++i) p[i] = 0;
        return pa;
    }

    Slot* slot(uint32_t idx, bool grow) {
        size_t leaf_no = idx / kPerLeaf;
        PhysAddr* link = &dir_;
        for (;;) {
            if (!*link) {
                if (!grow) return nullptr;
                if (!(*link = zeroed_page())) return nullptr;
            }
            Dir* dir = as_dir(*link);
            if (leaf_no < kDirSlots) {
                PhysAddr& leaf = dir->leaf[leaf_no];
                if (!leaf) {
                    if (!grow) return nullptr;
                    if (!(leaf = zeroed_page())) return nullptr;
                }
                return reinterpret_cast<Slot*>(to_virt_(leaf)) + idx % kPerLeaf;
            }
            leaf_no -= kDirSlots;
            link = &dir->next;
        }
    }

    const KernelCallbacks* cb_ = nullptr;
    ToVirt to_virt_ = nullptr;
    PhysAddr dir_ = 0;
    uint32_t max_ids_ = 0, hint_ = 0;
};

} // namespace hal
