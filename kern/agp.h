// AGP GART chipsets, AGP 2.0 mode negotiation and the translation table the kernel keeps for a bridge
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "hal/hal.h"

namespace kern::agp {

// AGP capability registers and status/command bits (AGP 2.0, 6.1)
constexpr uint8_t kCapStatus = 4, kCapCommand = 8;
constexpr uint32_t kRates = 7, kFastWrite = 1u << 4, kEnable = 1u << 8, kSideBand = 1u << 9, kRqShift = 24;

struct Bridge {
    uint8_t bus, slot, func;
};

// What differs between chipsets; they program the host bridge through the HAL's configuration space access
struct Ops {
    void (*enable)(const hal::HalOps& hal, const Bridge& b, hal::PhysAddr table); // translation through the table on
    void (*flush)(const hal::HalOps& hal, const Bridge& b);                       // the bridge forgets cached entries
    void (*disable)(const hal::HalOps& hal, const Bridge& b);
    uint32_t (*pte)(hal::PhysAddr page);
    uint64_t reach; // the table and the pages lie below
};

struct Chipset {
    uint16_t vendor, device;
    const char* name;
    const Ops* ops;
};

// The entry of a supported host bridge, null for others
const Chipset* chipset(uint16_t vendor, uint16_t device);

// AGP 2.0 command from the status of both ends and the bits allowed (0: all); 0 without a common rate
uint32_t command(uint32_t bridge_status, uint32_t dev_status, uint32_t allowed);

// The entries of an aperture. A bound page has the tag of its owner (non-zero), a free one points at the scratch page.
class Table {
public:
    void init(const Ops* ops, uint32_t* entries, uint32_t* tags, uint32_t count, hal::PhysAddr scratch) {
        ops_ = ops, entries_ = entries, tags_ = tags, count_ = count, free_ = ops->pte(scratch);
        for (uint32_t i = 0; i < count; ++i) entries_[i] = free_, tags_[i] = 0;
    }
    uint32_t count() const { return count_; }
    uint32_t entry(uint32_t page) const { return entries_[page]; }
    uint32_t tag(uint32_t page) const { return tags_[page]; }
    bool in_range(uint32_t page, uint32_t n) const { return n != 0 && page < count_ && n <= count_ - page; }
    bool unbound(uint32_t page, uint32_t n) const {
        for (uint32_t i = 0; i < n; ++i)
            if (tags_[page + i]) return false;
        return true;
    }
    // Page i of the range is pa(i)
    template <class PageAt> void bind(uint32_t page, uint32_t n, uint32_t tag, PageAt pa) {
        for (uint32_t i = 0; i < n; ++i) entries_[page + i] = ops_->pte(pa(i)), tags_[page + i] = tag;
    }
    // Points the range at the scratch page; the tags stay for untag() once the bridge has forgotten the entries
    void clear(uint32_t page, uint32_t n) {
        for (uint32_t i = 0; i < n; ++i) entries_[page + i] = free_;
    }
    // drop(tag, pages) for each run of one tag
    template <class Drop> void untag(uint32_t page, uint32_t n, Drop drop) {
        for (uint32_t i = 0; i < n;) {
            const uint32_t t = tags_[page + i];
            uint32_t run = 0;
            while (i + run < n && tags_[page + i + run] == t) tags_[page + i + run] = 0, ++run;
            if (t) drop(t, run);
            i += run;
        }
    }

private:
    const Ops* ops_ = nullptr;
    uint32_t* entries_ = nullptr;
    uint32_t* tags_ = nullptr;
    uint32_t count_ = 0, free_ = 0;
};

} // namespace kern::agp
