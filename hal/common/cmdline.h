// Kernel command line lookup for the HALs
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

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

} // namespace hal
