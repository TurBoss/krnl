// Values of the files in /proc and /dev that hold key=value pairs
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "libc/string.h"

#include <stdint.h>

namespace usr {

inline bool proc_value(const char* buf, const char* key, uint64_t& out) {
    const size_t klen = strlen(key);
    const char* p = buf;
    while (*p != '\0') {
        if ((p == buf || p[-1] == ' ' || p[-1] == '\n' || p[-1] == '\t') &&
            strncmp(p, key, klen) == 0 && p[klen] == '=') {
            p += klen + 1;
            if (*p < '0' || *p > '9') return false;
            uint64_t v = 0;
            while (*p >= '0' && *p <= '9') {
                v = v * 10ULL + static_cast<uint64_t>(*p - '0');
                ++p;
            }
            out = v;
            return true;
        }
        ++p;
    }
    return false;
}

} // namespace usr
