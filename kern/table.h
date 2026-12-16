// Growing table whose entries never move
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "vec.h"

namespace kern {

// The first kInline entries are part of the table, the others come in zeroed page-sized chunks. References stay
// valid until release(). Constant-initialisable; zeroed memory must be a valid unused T.
template <typename T, size_t kInline = 0>
class Table {
    static constexpr size_t kPages = (sizeof(T) * 8u + Pmm::kPageSize - 1u) / Pmm::kPageSize; // 8 entries at least
    static constexpr size_t kPer = kPages * Pmm::kPageSize / sizeof(T);

public:
    size_t size() const { return kInline + chunks_.size() * kPer; }
    T& operator[](size_t i) { return i < kInline ? first_[i] : chunks_[(i - kInline) / kPer][(i - kInline) % kPer]; }
    const T& operator[](size_t i) const { return const_cast<Table&>(*this)[i]; }

    // Makes entries [0, n) usable.
    bool reserve(size_t n) {
        while (size() < n) {
            Pmm* pmm = PageHeap::pmm;
            if (!pmm || !chunks_.reserve(chunks_.size() + 1u)) return false;
            const hal::PhysAddr pa = pmm->alloc_contiguous(kPages);
            if (pa == 0) return false;
            if (pa + kPages * Pmm::kPageSize - 1u > ~uintptr_t{0}) {
                pmm->free_contiguous(pa, kPages);
                return false;
            }
            auto* chunk = reinterpret_cast<T*>(PageHeap::direct_base + static_cast<uintptr_t>(pa));
            __builtin_memset(static_cast<void*>(chunk), 0, kPages * Pmm::kPageSize);
            chunks_.push_back(chunk);
        }
        return true;
    }

    // Frees the chunks and resets the inline entries.
    void release() {
        for (T* c : chunks_) PageHeap::pmm->free_contiguous(reinterpret_cast<uintptr_t>(c) - PageHeap::direct_base, kPages);
        chunks_.release();
        for (size_t i = 0; i < kInline; ++i) first_[i] = T{};
    }

private:
    T first_[kInline ? kInline : 1] = {};
    Vec<T*> chunks_;
};

} // namespace kern
