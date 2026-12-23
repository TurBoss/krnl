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

// Ranges may only overlap where an earlier entry lies inside a later one: a PRM-listed ID before its platform range.
template <class T, size_t N> constexpr bool ids_ok(const IdRange<T> (&table)[N]) {
    for (size_t i = 0; i < N; ++i) {
        if (table[i].lo > table[i].hi) return false;
        for (size_t j = i + 1; j < N; ++j)
            if (table[i].lo <= table[j].hi && table[j].lo <= table[i].hi && (table[i].lo < table[j].lo || table[i].hi > table[j].hi))
                return false;
    }
    return true;
}

} // namespace fb::intel
