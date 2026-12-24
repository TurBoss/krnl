// Open Firmware device tree flattened into memory claimed from Open Firmware, grown until the tree fits
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Shared by the PowerPC Mac99 HALs; nothing but the client interface is called (ppc32 runs it position independent).

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "ofw_fdt.h"

namespace hal::ofw {

// Where the tree may be put: [floor, limit) without [avoid_lo, avoid_hi)
struct ClaimRange {
    uint32_t floor, limit, avoid_lo, avoid_hi;
    bool fits(uint32_t base, uint32_t size) const {
        const uint64_t end = uint64_t{base} + size;
        return base != ~0u && base >= floor && end <= limit && (end <= avoid_lo || base >= avoid_hi);
    }
};

struct ClaimedTree {
    uint32_t base = 0, size = 0; // the blob, size 0 without one
    uint32_t tried = 0;          // largest buffer tried, 0: no device tree
};

namespace detail {

template <typename Cell, typename CallFn>
uint32_t of_claim(CallFn& call, uint32_t virt, uint32_t size, uint32_t align) {
    Cell a[7] = {cell_of<Cell>("claim"), 3, 1, virt, size, align, static_cast<Cell>(-1)};
    call(a);
    return static_cast<uint32_t>(a[6]);
}

template <typename Cell, typename CallFn>
void of_release(CallFn& call, uint32_t virt, uint32_t size) {
    Cell a[5] = {cell_of<Cell>("release"), 2, 0, virt, size};
    call(a);
}

// size bytes at want if free (IEEE 1275 claim with align 0), else anywhere Open Firmware has inside r; ~0u without
template <typename Cell, typename CallFn>
uint32_t claim_in(CallFn& call, uint32_t size, uint32_t want, const ClaimRange& r) {
    constexpr uint32_t kMaxTries = 8;
    if (r.fits(want, size) && of_claim<Cell>(call, want, size, 0) == want) return want;
    uint32_t bad[kMaxTries], nbad = 0, got = ~0u;
    while (nbad < kMaxTries) {
        const uint32_t b = of_claim<Cell>(call, 0, size, 4096);
        if (b == ~0u) break;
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

// A buffer too small fails as a whole: it is released and doubled from 64 KiB up to 8 MiB, the tree never cut
template <typename Cell, typename CallFn>
ClaimedTree flatten_claimed(CallFn&& call, uint32_t want, const ClaimRange& r) {
    constexpr uint32_t kFirstBuf = 64u * 1024, kMaxBuf = 8u * 1024 * 1024;
    ClaimedTree t;
    Cell root[5] = {cell_of<Cell>("finddevice"), 1, 1, cell_of<Cell>("/"), static_cast<Cell>(-1)};
    call(root);
    if (root[4] == static_cast<Cell>(-1) || root[4] == 0) return t;
    for (uint32_t size = kFirstBuf; size <= kMaxBuf; size *= 2u) {
        t.tried = size;
        const uint32_t base = detail::claim_in<Cell>(call, size, want, r);
        if (base == ~0u) return t;
        const uint32_t n = flatten_to_fdt<Cell>(reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(base)), size, call);
        if (n) {
            t.base = base, t.size = n;
            return t;
        }
        detail::of_release<Cell>(call, base, size);
    }
    return t;
}

} // namespace hal::ofw
