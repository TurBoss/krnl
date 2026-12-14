// Growable PMM-backed array for trivially copyable kernel records
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "pmm.h"

namespace kern {

struct PageHeap {
    static inline Pmm* pmm = nullptr;
    static inline uintptr_t direct_base = 0;
};

// Constant-initialisable (no static constructor); storage doubles in whole pages on demand.
template <typename T>
class Vec {
public:
    size_t size() const { return size_; }
    bool empty() const { return size_ == 0; }
    T& operator[](size_t i) { return data_[i]; }
    const T& operator[](size_t i) const { return data_[i]; }
    T* begin() { return data_; }
    T* end() { return data_ + size_; }
    const T* begin() const { return data_; }
    const T* end() const { return data_ + size_; }

    T* push_back(const T& v) {
        if (size_ == cap_ && !grow()) return nullptr;
        data_[size_] = v;
        return &data_[size_++];
    }

    void erase(size_t i) {
        if (i >= size_) return;
        for (size_t j = i + 1; j < size_; ++j) data_[j - 1] = data_[j];
        --size_;
    }

    void clear() { size_ = 0; }

private:
    bool grow() {
        Pmm* pmm = PageHeap::pmm;
        if (!pmm) return false;
        const size_t pages = pages_ ? pages_ * 2u : (sizeof(T) + Pmm::kPageSize - 1u) / Pmm::kPageSize;
        const hal::PhysAddr pa = pmm->alloc_contiguous(pages);
        if (pa == 0) return false;
#if __SIZEOF_POINTER__ == 4
        if (pa + static_cast<uint64_t>(pages) * Pmm::kPageSize > 0xFFFFFFFFULL) {
            pmm->free_contiguous(pa, pages);
            return false;
        }
#endif
        T* nd = reinterpret_cast<T*>(PageHeap::direct_base + static_cast<uintptr_t>(pa));
        for (size_t i = 0; i < size_; ++i) nd[i] = data_[i];
        if (pa_ != 0) pmm->free_contiguous(pa_, pages_);
        data_ = nd;
        pa_ = pa;
        pages_ = pages;
        cap_ = pages * Pmm::kPageSize / sizeof(T);
        return true;
    }

    T* data_ = nullptr;
    size_t size_ = 0;
    size_t cap_ = 0;
    hal::PhysAddr pa_ = 0;
    size_t pages_ = 0;
};

} // namespace kern
