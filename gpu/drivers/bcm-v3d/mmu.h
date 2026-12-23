// Broadcom V3D single-level MMU page table
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "abi/endian.h"
#include <stddef.h>
#include <stdint.h>

namespace fb::v3d {

// One 32-bit entry per 4 KiB page of GPU VA. 64 KiB and 1 MiB pages set the size bit in every entry of the group,
// each entry still holding its own frame (Linux v3d_mmu.c).
namespace pte {
constexpr uint32_t kValid = 1u << 28, kWritable = 1u << 29, kBig = 1u << 30, kSuper = 1u << 31;
constexpr uint32_t kFrameMask = (1u << 24) - 1u;
constexpr uint32_t kPage = 4096u, kBigPage = 1u << 16, kSuperPage = 1u << 20;
constexpr uint64_t kMaxBus = uint64_t{1} << 36; // 24 frame bits
} // namespace pte

class PageTable {
public:
    // entries: CPU view of the table the MMU reads, in its little-endian layout; all of it is unmapped here
    void attach(uint32_t* entries, uint32_t count) {
        t_ = entries, n_ = count;
        for (uint32_t i = 0; i < n_; ++i) t_[i] = 0;
    }
    uint32_t entries() const { return n_; }
    uint64_t va_bytes() const { return uint64_t{n_} * pte::kPage; }

    // Pages of page bytes each (a multiple of 4 KiB) at bus[i], mapped from va on; the largest page sizes that fit
    bool map(uint64_t va, const uint64_t* bus, uint32_t count, uint32_t page, bool writable) {
        if (!page || page % pte::kPage) return false;
        for (uint32_t i = 0; i < count; ++i)
            if (bus[i] % pte::kPage || bus[i] + page > pte::kMaxBus) return false;
        const uint32_t per = page / pte::kPage;
        return map_at(va, uint64_t{count} * per, writable,
                      [&](uint64_t i) { return bus[i / per] + (i % per) * pte::kPage; });
    }
    bool map_linear(uint64_t va, uint64_t bus, uint64_t bytes, bool writable) {
        if (bytes % pte::kPage || bus % pte::kPage || bus + bytes > pte::kMaxBus) return false;
        return map_at(va, bytes / pte::kPage, writable, [&](uint64_t i) { return bus + i * pte::kPage; });
    }
    // Large pages that the range cuts keep their other entries as 4 KiB pages
    void unmap(uint64_t va, uint64_t bytes) {
        const uint64_t from = va / pte::kPage, to = (va + bytes + pte::kPage - 1) / pte::kPage;
        if (from >= n_) return;
        const uint32_t end = static_cast<uint32_t>(to < n_ ? to : n_);
        split(static_cast<uint32_t>(from)), split(end);
        for (uint32_t i = static_cast<uint32_t>(from); i < end; ++i) t_[i] = 0;
    }
    uint32_t entry(uint64_t va) const { return va / pte::kPage < n_ ? abi::le32_to_cpu(t_[va / pte::kPage]) : 0u; }
    // The bus address the MMU reads at va, false where nothing is mapped
    bool translate(uint64_t va, uint64_t& bus, bool& writable) const {
        const uint32_t e = entry(va);
        if (!(e & pte::kValid)) return false;
        bus = uint64_t{e & pte::kFrameMask} * pte::kPage + va % pte::kPage;
        writable = e & pte::kWritable;
        return true;
    }

private:
    template <class At> bool map_at(uint64_t va, uint64_t small, bool writable, const At& at) {
        if (va % pte::kPage || va / pte::kPage + small > n_) return false;
        const uint64_t first = va / pte::kPage;
        for (uint64_t i = 0; i < small;) {
            const uint64_t pa = at(i);
            uint32_t run = 1, flag = 0;
            if (fits(first + i, pa, small - i, pte::kSuperPage, at, i)) run = pte::kSuperPage / pte::kPage, flag = pte::kSuper;
            else if (fits(first + i, pa, small - i, pte::kBigPage, at, i)) run = pte::kBigPage / pte::kPage, flag = pte::kBig;
            const uint32_t e = pte::kValid | (writable ? pte::kWritable : 0u) | flag;
            for (uint32_t j = 0; j < run; ++j)
                t_[first + i + j] = abi::cpu_to_le32(e | static_cast<uint32_t>((pa / pte::kPage + j) & pte::kFrameMask));
            i += run;
        }
        return true;
    }
    template <class At>
    static bool fits(uint64_t index, uint64_t pa, uint64_t left, uint32_t size, const At& at, uint64_t i) {
        const uint32_t pages = size / pte::kPage;
        if (left < pages || index % pages || pa % size) return false;
        for (uint32_t j = 1; j < pages; ++j)
            if (at(i + j) != pa + uint64_t{j} * pte::kPage) return false;
        return true;
    }
    void split(uint32_t at) {
        if (at >= n_) return;
        constexpr uint32_t kSizes[] = {pte::kSuperPage, pte::kBigPage};
        for (uint32_t size : kSizes) {
            const uint32_t pages = size / pte::kPage, flag = size == pte::kSuperPage ? pte::kSuper : pte::kBig;
            const uint32_t group = at / pages * pages;
            if (group == at || !(abi::le32_to_cpu(t_[group]) & flag)) continue;
            for (uint32_t j = 0; j < pages && group + j < n_; ++j)
                t_[group + j] = abi::cpu_to_le32(abi::le32_to_cpu(t_[group + j]) & ~(pte::kSuper | pte::kBig));
        }
    }

    uint32_t* t_ = nullptr;
    uint32_t n_ = 0;
};

// Table entries for a GPU VA space of va_bytes; the MMU reads entries up to the address cap (open question: whether
// it fetches entries above the cap), so one more 1 MiB group stays unmapped behind it.
constexpr uint32_t table_entries(uint64_t va_bytes) {
    return static_cast<uint32_t>((va_bytes + pte::kSuperPage - 1) / pte::kSuperPage * pte::kSuperPage / pte::kPage) +
           pte::kSuperPage / pte::kPage;
}
// ADDR_CAP: highest 1 MiB page of the VA space (unit after Linux v3d_regs.h MPAGE 11:0, not documented)
constexpr uint32_t addr_cap_mpage(uint64_t va_bytes) {
    return static_cast<uint32_t>((va_bytes + pte::kSuperPage - 1) / pte::kSuperPage - 1) & 0xfffu;
}

} // namespace fb::v3d
