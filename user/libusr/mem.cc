// User-space freestanding memory and string primitives
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "../common/memops.h"

extern "C" {

void* memcpy(void* dst, const void* src, size_t n) {
    usr::memops::copy_up(dst, src, n);
    return dst;
}

void* memmove(void* dst, const void* src, size_t n) {
    if (dst < src) usr::memops::copy_up(dst, src, n);
    else if (dst > src) usr::memops::copy_down(dst, src, n);
    return dst;
}

void* memset(void* dst, int c, size_t n) {
    usr::memops::fill(dst, static_cast<uint8_t>(c), n);
    return dst;
}

int memcmp(const void* a, const void* b, size_t n) { return usr::memops::compare(a, b, n); }

// GCC lacks Clang's -fno-c++-static-destructors; freestanding servers never run atexit hooks.
[[gnu::weak]] int atexit(void (*)()) { return 0; }

} // extern "C"
