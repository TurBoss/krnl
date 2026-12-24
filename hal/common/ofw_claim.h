// Open Firmware device tree flattened into memory claimed from Open Firmware, grown until the tree fits
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Shared by the PowerPC Mac99 and sparc64 sun4u HALs; nothing but the client interface is called (ppc32 runs it
// position independent).

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "ofw_fdt.h"

namespace hal::ofw {

constexpr uint64_t kNoClaim = ~uint64_t{0}; // a failed claim; as the wanted address: claim anywhere

// Where the tree may be put: [floor, limit) without [avoid_lo, avoid_hi)
struct ClaimRange {
    uint64_t floor, limit, avoid_lo, avoid_hi;
    bool fits(uint64_t base, uint64_t size) const {
        const uint64_t end = base + size;
        return base != kNoClaim && end > base && base >= floor && end <= limit && (end <= avoid_lo || base >= avoid_hi);
    }
};

struct ClaimedTree {
    uint64_t base = 0;  // the blob
    uint32_t size = 0;  // 0 without one
    uint32_t cap = 0;   // bytes claimed at base, which stay claimed with the blob
    uint32_t tried = 0; // largest buffer tried, 0: no device tree
};

namespace detail {

template <typename Cell, typename CallFn>
uint64_t of_claim(CallFn& call, uint64_t virt, uint32_t size, uint32_t align) {
    Cell a[7] = {cell_of<Cell>("claim"), 3, 1, static_cast<Cell>(virt), size, align, static_cast<Cell>(-1)};
    call(a);
    return a[6] == static_cast<Cell>(-1) ? kNoClaim : uint64_t{a[6]};
}

template <typename Cell, typename CallFn>
void of_release(CallFn& call, uint64_t virt, uint32_t size) {
    Cell a[5] = {cell_of<Cell>("release"), 2, 0, static_cast<Cell>(virt), size};
    call(a);
}

// size bytes at want if free (IEEE 1275 claim with align 0; kNoClaim skips that), else anywhere Open Firmware has
// inside r; kNoClaim without
template <typename Cell, typename CallFn>
uint64_t claim_in(CallFn& call, uint32_t size, uint64_t want, const ClaimRange& r) {
    constexpr uint32_t kMaxTries = 8;
    if (want != kNoClaim && r.fits(want, size) && of_claim<Cell>(call, want, size, 0) == want) return want;
    uint64_t bad[kMaxTries], got = kNoClaim;
    uint32_t nbad = 0;
    while (nbad < kMaxTries) {
        const uint64_t b = of_claim<Cell>(call, 0, size, 4096);
        if (b == kNoClaim) break;
        if (r.fits(b, size)) {
            got = b;
            break;
        }
        bad[nbad++] = b; // kept claimed so that Open Firmware offers other memory next
    }
    while (nbad) of_release<Cell>(call, bad[--nbad], size);
    return got;
}

} // namespace detail

// A buffer too small fails as a whole: it is released and doubled from 64 KiB until a claim fails or the buffer
// outgrows the range or 32 bits, the tree never cut. want: the address to try first, kNoClaim for none.
template <typename Cell, typename CallFn>
ClaimedTree flatten_claimed(CallFn&& call, uint64_t want, const ClaimRange& r) {
    constexpr uint32_t kFirstBuf = 64u * 1024, kLastBuf = 1u << 31;
    ClaimedTree t;
    Cell root[5] = {cell_of<Cell>("finddevice"), 1, 1, cell_of<Cell>("/"), static_cast<Cell>(-1)};
    call(root);
    if (root[4] == static_cast<Cell>(-1) || root[4] == 0) return t;
    for (uint32_t size = kFirstBuf; r.limit > r.floor && size <= r.limit - r.floor; size *= 2u) {
        t.tried = size;
        const uint64_t base = detail::claim_in<Cell>(call, size, want, r);
        if (base == kNoClaim) return t;
        const uint32_t n = flatten_to_fdt<Cell>(reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(base)), size, call);
        if (n) {
            t.base = base, t.size = n, t.cap = size;
            return t;
        }
        detail::of_release<Cell>(call, base, size);
        if (size == kLastBuf) break;
    }
    return t;
}

} // namespace hal::ofw
