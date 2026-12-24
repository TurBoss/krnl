// vrtl: a file of a guest in memory
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "vm.h"

namespace vrtl {

struct Image {
    uint8_t* data = nullptr;
    size_t size = 0;
    ~Image();
    bool read(const char* path); // prints why it cannot
    // A 64-bit ELF: its segments go to their physical addresses. entry is physical too, end behind the last byte.
    // False if it is none, or after a message if it does not fit.
    bool load_elf(Vm& vm, uint64_t& entry, uint64_t& end) const;
};

} // namespace vrtl
