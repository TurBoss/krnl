// Numbers of command lines
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "libc/stdlib.h"

namespace usr {

template <class T> struct SameType { using Type = T; };

// The whole of s as a number from lo to hi, neither negative; decimal, 0x or octal
template <class T> bool parse_num(const char* s, typename SameType<T>::Type lo, typename SameType<T>::Type hi, T* out) {
    char* end = nullptr;
    const unsigned long long v = strtoull(s, &end, 0);
    if (end == s || *end || v < static_cast<unsigned long long>(lo) || v > static_cast<unsigned long long>(hi)) return false;
    *out = static_cast<T>(v);
    return true;
}

} // namespace usr
