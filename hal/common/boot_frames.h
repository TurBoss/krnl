// Boot modules packed in the image: the frames behind the module list and the whole pages inside one
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "hal/hal.h"

namespace hal {

// The first entry with the frame of entry i: aliases such as su and passwd name the same one.
inline uint32_t frame_entry(const BootModule* mods, uint32_t i) {
    uint32_t j = 0;
    while (j < i && mods[j].data != mods[i].data) ++j;
    return j;
}

struct PageSpan {
    uint64_t base, end; // base == end: no whole page
};

// The whole pages inside [start, end).
inline PageSpan pages_inside(uint64_t start, uint64_t end, uint64_t page = 4096) {
    const uint64_t base = (start + (page - 1u)) & ~(page - 1u), top = end & ~(page - 1u);
    return top > base && base >= start ? PageSpan{base, top} : PageSpan{base, base};
}

} // namespace hal
