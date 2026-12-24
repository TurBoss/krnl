#!/usr/bin/env python3
# Prints include/fs/compose.h: letters and their combining marks as one character
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
import unicodedata as u

pairs = []
for c in range(0x80, 0x110000):
    parts = u.decomposition(chr(c)).split()
    if len(parts) != 2 or parts[0].startswith("<") or u.normalize("NFC", chr(c)) != chr(c):
        continue
    base, mark = (int(p, 16) for p in parts)
    if c < 0x10000:  # HFS+ knows no others (TN1150)
        pairs.append((base, mark, c))
pairs.sort()
out, line = [], "   "
for p in pairs:
    item = " {%s}," % ", ".join(f"{v:#x}" for v in p)
    if len(line) + len(item) > 140:
        out.append(line)
        line = "   "
    line += item
out.append(line)
table = "\n".join(out)
print(f"""// Letters with combining marks as one character, as names are typed (Unicode {u.unidata_version}, normalization form C)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
// Made by scripts/make-utf8-compose.py

#pragma once

#include "abi/utf8.h"

namespace utf8 {{

struct Pair {{
    uint16_t base, mark, both;
}};

// Sorted
inline constexpr Pair kPairs[] = {{
{table}
}};

// The one character for two, or 0
constexpr uint32_t compose(uint32_t base, uint32_t mark) {{
    if (base - 0x1100u < 19u && mark - 0x1161u < 21u) return 0xAC00u + ((base - 0x1100u) * 21u + (mark - 0x1161u)) * 28u;
    if (base - 0xAC00u < 11172u && (base - 0xAC00u) % 28u == 0u && mark - 0x11A8u < 27u) return base + (mark - 0x11A7u);
    size_t lo = 0, hi = sizeof(kPairs) / sizeof(kPairs[0]);
    while (lo < hi) {{
        const size_t mid = (lo + hi) / 2;
        const Pair& p = kPairs[mid];
        if (p.base == base && p.mark == mark) return p.both;
        if (p.base < base || (p.base == base && p.mark < mark)) lo = mid + 1;
        else hi = mid;
    }}
    return 0;
}}

// Passes characters on to put, composed. flush() at the end.
template <class Put> class Composer {{
public:
    explicit constexpr Composer(Put put) : put_(put) {{}}
    constexpr void feed(uint32_t c) {{
        if (held_)
            if (const uint32_t both = compose(char_, c)) return void(char_ = both);
        flush();
        char_ = c, held_ = true;
    }}
    constexpr void flush() {{
        if (held_) put_(char_);
        held_ = false;
    }}

private:
    Put      put_;
    uint32_t char_ = 0;
    bool     held_ = false;
}};

}} // namespace utf8""")
