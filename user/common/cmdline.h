// Whether the kernel command line has a word
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "common/read_all.h"

namespace usr {

// tag as a whole word of /proc/cmdline, e.g. "intel_gen6_modeset=1"
inline bool cmdline_has(abi::IoRing& ring, const char* tag) {
    Vec<char> text;
    if (!read_all(ring, "/proc/cmdline", text)) return false;
    const size_t len = cstr_len(tag);
    for (size_t i = 0; i + len < text.size(); ++i) { // read_all ends the text with a NUL
        if (__builtin_memcmp(text.data() + i, tag, len) != 0) continue;
        const char prev = i ? text[i - 1] : ' ', next = text[i + len];
        if ((prev == ' ' || prev == '\n') && (next == ' ' || next == '\n' || next == '\0')) return true;
    }
    return false;
}

} // namespace usr
