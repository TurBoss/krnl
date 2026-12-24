// Kernel command line lookup for the HALs
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

namespace hal {

// True when tok is one of the blank-separated words of cmdline.
inline bool cmdline_has(const char* cmdline, const char* tok) {
    const char* p = cmdline;
    while (*p) {
        while (*p == ' ' || *p == '\t') ++p;
        if (!*p) break;
        const char* t = tok;
        while (*p && *p != ' ' && *p != '\t' && *t && *p == *t) { ++p; ++t; }
        if (*t == '\0' && (*p == '\0' || *p == ' ' || *p == '\t')) return true;
        while (*p && *p != ' ' && *p != '\t') ++p;
    }
    return false;
}

// Number of the word key=<n> of cmdline, decimal or 0x hex; false without one.
inline bool cmdline_uint(const char* cmdline, const char* key, uint64_t& out) {
    for (const char* p = cmdline; *p;) {
        while (*p == ' ' || *p == '\t') ++p;
        const char* k = key;
        while (*k && *p == *k) ++p, ++k;
        if (!*k && *p == '=') {
            ++p;
            const unsigned base = p[0] == '0' && (p[1] == 'x' || p[1] == 'X') ? (p += 2, 16u) : 10u;
            uint64_t v = 0;
            bool any = false;
            for (;; ++p, any = true) {
                const char c = *p;
                const unsigned d = c >= '0' && c <= '9' ? unsigned(c - '0')
                                 : base == 16 && (c | 0x20) >= 'a' && (c | 0x20) <= 'f' ? unsigned((c | 0x20) - 'a' + 10)
                                 : 99u;
                if (d >= base) break;
                v = v * base + d;
            }
            if (any && (*p == '\0' || *p == ' ' || *p == '\t')) {
                out = v;
                return true;
            }
        }
        while (*p && *p != ' ' && *p != '\t') ++p;
    }
    return false;
}

} // namespace hal
