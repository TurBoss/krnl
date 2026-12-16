// Text output for hal::HalOps::boot_report
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace hal {

struct Report {
    void (*put)(const char* s, size_t len);

    Report& s(const char* str) {
        size_t n = 0;
        while (str[n] != '\0') ++n;
        put(str, n);
        return *this;
    }
    Report& u(uint32_t v) {
        char b[10];
        size_t n = sizeof(b);
        do b[--n] = static_cast<char>('0' + v % 10u); while ((v /= 10u) != 0);
        put(b + n, sizeof(b) - n);
        return *this;
    }
    Report& x(uint64_t v) {
        char b[18];
        size_t n = sizeof(b);
        do b[--n] = "0123456789abcdef"[v & 15u]; while ((v >>= 4) != 0);
        b[--n] = 'x', b[--n] = '0';
        put(b + n, sizeof(b) - n);
        return *this;
    }
};

} // namespace hal
