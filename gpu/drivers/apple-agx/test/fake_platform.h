// Host fake of the AGX platform: a physical arena in 16 KiB pages and an independent UAT table walker
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <map>
#include <vector>

#include "drivers/apple-agx/fwmem.h"

namespace agx_fake {

constexpr uint64_t kPg = 16384;

// Pages are handed out in reverse order so that buffers are never physically contiguous
struct Phys {
    uint64_t base = 0x10'0000'0000ull;
    std::map<uint64_t, uint8_t*> page;  // pa -> host memory
    std::vector<uint64_t> free_list;
    uint64_t next = 0;
    uint32_t tlbi_calls = 0, allocs = 0, frees = 0;
    uint64_t live_pages = 0, fail_after = ~0ull;
    std::vector<std::pair<uint32_t, uint64_t>> tlbi_log;  // asid, va

    std::map<uint64_t, bool> in_buf;  // pages whose memory belongs to a DmaBuf CPU view
    ~Phys() {
        for (auto& [pa, p] : page)
            if (!in_buf[pa]) std::free(p);
    }
    uint64_t take() {
        uint64_t pa;
        if (!free_list.empty()) {
            pa = free_list.back();
            free_list.pop_back();
        } else {
            pa = base + (next++ ^ 1) * kPg;
            page[pa] = static_cast<uint8_t*>(std::aligned_alloc(kPg, kPg));
        }
        std::memset(page[pa], 0xA5, kPg);
        ++live_pages;
        return pa;
    }
    uint8_t* at(uint64_t pa) {
        auto it = page.find(pa & ~(kPg - 1));
        return it == page.end() ? nullptr : it->second + (pa & (kPg - 1));
    }
};

inline bool dma_alloc(void* ctx, uint64_t bytes, bool, fb::apple_agx::DmaBuf& out) {
    auto* ph = static_cast<Phys*>(ctx);
    if (!bytes || (bytes & (kPg - 1)) || ph->allocs >= ph->fail_after) return false;
    ++ph->allocs;
    const uint64_t n = bytes / kPg;
    // One contiguous CPU view; the pages of the arena point into it
    auto* cpu = static_cast<uint8_t*>(std::aligned_alloc(kPg, bytes));
    std::memset(cpu, 0x5A, bytes);
    out.pages.clear();
    for (uint64_t i = 0; i < n; ++i) {
        const uint64_t pa = ph->take();
        std::free(ph->page[pa]);
        ph->page[pa] = nullptr;
        ph->in_buf[pa] = true;
        out.pages.push(pa);
    }
    for (uint64_t i = 0; i < n; ++i) ph->page[out.pages[i]] = cpu + i * kPg;
    out.cpu = cpu;
    out.bytes = bytes;
    out.handle = 1;
    return true;
}

inline void dma_free(void* ctx, fb::apple_agx::DmaBuf& b) {
    auto* ph = static_cast<Phys*>(ctx);
    ++ph->frees;
    for (uint64_t pa : b.pages) {
        ph->page[pa] = static_cast<uint8_t*>(std::aligned_alloc(kPg, kPg));
        ph->in_buf[pa] = false;
        ph->free_list.push_back(pa);
        --ph->live_pages;
    }
    std::free(b.cpu);
    b.cpu = nullptr;
    b.pages.reset();
}

inline void tlbi(void* ctx, uint32_t asid, uint64_t va, uint64_t) {
    auto* ph = static_cast<Phys*>(ctx);
    ++ph->tlbi_calls;
    ph->tlbi_log.push_back({asid, va});
}

inline fb::apple_agx::Platform platform(Phys& ph) {
    fb::apple_agx::Platform p;
    p.ctx = &ph;
    p.dma_alloc = dma_alloc;
    p.dma_free = dma_free;
    p.tlbi = tlbi;
    return p;
}

// UAT walk written from the format description (16 KiB granule, 3 levels of 11 bits, valid = 3)
struct Walk {
    bool ok = false;
    uint64_t pa = 0, pte = 0;
};
inline Walk walk(Phys& ph, uint64_t ttb, uint64_t va, uint32_t oas = 40) {
    Walk w;
    const uint64_t omask = ((1ull << oas) - 1) & ~(kPg - 1);
    uint64_t table = ttb;
    va &= (1ull << 39) - 1;
    const uint32_t shifts[3] = {36, 25, 14};
    for (int l = 0; l < 3; ++l) {
        uint8_t* t = ph.at(table);
        if (!t) return w;
        uint64_t e;
        std::memcpy(&e, t + ((va >> shifts[l]) & 0x7FF) * 8, 8);
        if ((e & 3) != 3) return w;
        if (l == 2) {
            w.ok = true, w.pte = e, w.pa = (e & omask) | (va & (kPg - 1));
            return w;
        }
        table = e & omask;
    }
    return w;
}

}  // namespace agx_fake
