// Sleeping lock of the libc and C++ runtime modules
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

namespace krnl_libc {

// 0 free, 1 held, 2 held and waited for
bool word_try_lock(volatile uint32_t* w);
void word_lock(volatile uint32_t* w);
void word_unlock(volatile uint32_t* w);

struct Lock {
    uint32_t word;
    void lock() { word_lock(&word); }
    void unlock() { word_unlock(&word); }
    void reset() { word = 0; } // in a fork child: the holder is not there
};

class Guard {
    Lock& l_;

public:
    explicit Guard(Lock& l) : l_(l) { l_.lock(); }
    ~Guard() { l_.unlock(); }
    Guard(const Guard&) = delete;
    Guard& operator=(const Guard&) = delete;
};

} // namespace krnl_libc
