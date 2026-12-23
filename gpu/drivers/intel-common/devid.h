// Intel GPU drivers: device ID matching, IDs listed in the PRMs first, then the platform ranges
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

namespace fb::intel {

template <class T> struct IdRange {
    uint16_t lo, hi; // inclusive
    T value;
};

// Value of the first entry whose range holds the device ID, none if there is none.
template <class T, size_t N> constexpr T match_id(const IdRange<T> (&table)[N], uint16_t device, T none = T{}) {
    for (const IdRange<T>& r : table)
        if (device >= r.lo && device <= r.hi) return r.value;
    return none;
}

} // namespace fb::intel
