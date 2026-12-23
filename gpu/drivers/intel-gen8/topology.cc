// Intel Gen8 to Gen11 slices, subslices and EUs from the fuse mirror registers
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "topology.h"

namespace fb::gen8 {

namespace {

constexpr uint32_t kEusPerSubslice = 8; // one disable bit per EU, 8 bits per subslice

uint32_t ones(uint32_t v) { return static_cast<uint32_t>(__builtin_popcount(v)); }

// Gen9: 3 slices of up to 4 subslices, the subslice disable bits hold for each slice
Topology gen9(const uint32_t (&raw)[4]) {
    Topology t;
    t.slice_mask = raw[0] >> 25 & 7;
    const uint32_t ss_off = raw[0] >> 20 & 0xf;
    for (uint32_t s = 0; s < 3; ++s) {
        if (!(t.slice_mask >> s & 1)) continue;
        for (uint32_t j = 0; j < 4; ++j) {
            if (ss_off >> j & 1) continue;
            const uint32_t eu_off = raw[1 + s] >> (8 * j) & 0xff;
            if (ones(eu_off) == kEusPerSubslice) continue;
            t.subslice_mask |= 1u << (4 * s + j);
            t.eus += kEusPerSubslice - ones(eu_off);
        }
    }
    return t;
}

// ICL: slice enables, 8 subslice disable bits per slice, and one EU disable mask for every subslice
Topology gen11(const uint32_t (&raw)[4]) {
    Topology t;
    t.slice_mask = raw[2] & 0xff;
    const uint32_t eus = kEusPerSubslice - ones(raw[1] & 0xff);
    for (uint32_t s = 0; s < 4; ++s) {
        if (!(t.slice_mask >> s & 1)) continue;
        t.subslice_mask |= ~raw[3] & 0xffu << (8 * s);
    }
    t.eus = ones(t.subslice_mask) * eus;
    return t;
}

} // namespace

Topology topology_decode(uint32_t verx10, const uint32_t (&raw)[4]) {
    Topology t = verx10 >= 110 ? gen11(raw) : verx10 >= 90 ? gen9(raw) : Topology{};
    for (uint32_t i = 0; i < 4; ++i) t.raw[i] = raw[i];
    t.known = verx10 >= 90;
    t.subslices = ones(t.subslice_mask);
    return t;
}

} // namespace fb::gen8
