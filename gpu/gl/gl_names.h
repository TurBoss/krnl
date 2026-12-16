// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
// Object names and the objects behind them, sparse in both name and memory.
#pragma once

namespace glint {

constexpr uint32_t kNamesPerPage = 4096;

// Names in use. New names are the lowest free ones, 0 is never free
struct NameSet {
    struct Page {
        uint32_t used[kNamesPerPage / 32];
        uint32_t count;
    };
    DynArray<Page*> pages;
    size_t first; // no page below has a free name

    Page* page(size_t i) {
        if (i >= pages.count && !pages.resize(i + 1u)) return nullptr;
        if (!pages[i]) {
            Page* p = static_cast<Page*>(usr::malloc(sizeof(Page)));
            if (!p) return nullptr;
            __builtin_memset(p, 0, sizeof(Page));
            if (!i) p->used[0] = 1u, p->count = 1u;
            pages[i] = p;
        }
        return pages[i];
    }
    bool has(uint32_t id) const {
        const size_t i = id / kNamesPerPage;
        return id && i < pages.count && pages[i] && pages[i]->used[id % kNamesPerPage / 32u] >> id % 32u & 1u;
    }
    bool add(uint32_t id) {
        if (!id || has(id)) return id != 0u;
        Page* p = page(id / kNamesPerPage);
        if (!p) return false;
        p->used[id % kNamesPerPage / 32u] |= 1u << id % 32u;
        ++p->count;
        return true;
    }
    void remove(uint32_t id) {
        if (!has(id)) return;
        const size_t i = id / kNamesPerPage;
        pages[i]->used[id % kNamesPerPage / 32u] &= ~(1u << id % 32u);
        --pages[i]->count;
        if (i < first) first = i;
    }
    // Takes n free names; false without memory, then none are taken
    bool take(uint32_t n, uint32_t* out) {
        uint32_t k = 0;
        for (size_t i = first; k < n; ++i) {
            Page* p = i <= ~0u / kNamesPerPage ? page(i) : nullptr;
            if (!p) {
                while (k) remove(out[--k]);
                return false;
            }
            for (uint32_t w = 0; k < n && p->count < kNamesPerPage && w < kNamesPerPage / 32u; ++w) {
                for (uint32_t free = ~p->used[w]; free && k < n; free &= free - 1u) {
                    const uint32_t bit = static_cast<uint32_t>(__builtin_ctz(free));
                    p->used[w] |= 1u << bit;
                    ++p->count;
                    out[k++] = static_cast<uint32_t>(i) * kNamesPerPage + w * 32u + bit;
                }
            }
            first = i;
        }
        return true;
    }
    void release() {
        for (size_t i = 0; i < pages.count; ++i) usr::free(pages[i]);
        pages.release();
        first = 0;
    }
};

// Zero-initialised objects by name, allocated in groups on first use; their addresses do not change
template <class T> struct NameTable {
    static constexpr uint32_t kGroup = 64, kGroups = kNamesPerPage / kGroup;
    struct Page { T* group[kGroups]; };
    DynArray<Page*> pages;

    T* find(uint32_t id) const {
        const size_t i = id / kNamesPerPage;
        if (!id || i >= pages.count || !pages[i]) return nullptr;
        T* g = pages[i]->group[id % kNamesPerPage / kGroup];
        return g ? g + id % kGroup : nullptr;
    }
    T* ensure(uint32_t id) {
        const size_t i = id / kNamesPerPage;
        if (!id || (i >= pages.count && !pages.resize(i + 1u))) return nullptr;
        if (!pages[i] && !(pages[i] = zeroed<Page>(1))) return nullptr;
        T*& g = pages[i]->group[id % kNamesPerPage / kGroup];
        if (!g) g = zeroed<T>(kGroup);
        return g ? g + id % kGroup : nullptr;
    }
    template <class F> void each(F&& fn) {
        for (size_t i = 0; i < pages.count; ++i)
            for (uint32_t j = 0; pages[i] && j < kGroups; ++j)
                for (uint32_t k = 0; pages[i]->group[j] && k < kGroup; ++k)
                    fn(static_cast<uint32_t>(i) * kNamesPerPage + j * kGroup + k, pages[i]->group[j][k]);
    }
    void release() {
        for (size_t i = 0; i < pages.count; ++i) {
            for (uint32_t j = 0; pages[i] && j < kGroups; ++j) usr::free(pages[i]->group[j]);
            usr::free(pages[i]);
        }
        pages.release();
    }

private:
    template <class U> static U* zeroed(size_t n) {
        void* p = usr::malloc(n * sizeof(U));
        if (p) __builtin_memset(p, 0, n * sizeof(U));
        return static_cast<U*>(p);
    }
};

} // namespace glint
