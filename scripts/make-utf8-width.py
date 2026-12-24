#!/usr/bin/env python3
# Prints include/abi/utf8_width.h: which characters take no column, and which take two
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
"""make-utf8-width.py [--rivr] > include/abi/utf8_width.h, or > rivr/lib/std/uwidth.rv"""
import sys
import unicodedata as u


def ranges(is_in):
    """Joined over characters that are not assigned."""
    out, joins = [], False
    for c in range(0x80, 0x110000):
        if is_in(c):
            if joins:
                out[-1][1] = c
            else:
                out.append([c, c])
            joins = True
        elif u.category(chr(c)) != "Cn":
            joins = False
    return out


def is_zero(c):
    return (u.category(chr(c)) in ("Mn", "Me", "Cf") and c != 0xAD) or 0x1160 <= c <= 0x11FF or 0xD7B0 <= c <= 0xD7FF


def lines(values):
    out, line = [], "   "
    for v in values:
        if len(line) + len(v) + 2 > 150:
            out.append(line)
            line = "   "
        line += f" {v},"
    return "\n".join(out + [line])


zero = [f"{a << 11 | b - a:#x}" for a, b in ranges(is_zero)]
wide = [f"{v:#x}" for r in ranges(lambda c: u.east_asian_width(chr(c)) in "WF" and not is_zero(c)) for v in r]
if "--rivr" in sys.argv:
    print(f"""// rivr - std.uwidth: the characters without a column, and those with two (Unicode {u.unidata_version})
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
// Made by krnl's scripts/make-utf8-width.py

// first << 11 | (last - first)
pub const []u32 UTF8_ZERO = [
{lines(zero)}
];

// first, last
pub const []u32 UTF8_WIDE = [
{lines(wide)}
];""")
else:
    print(f"""// The characters without a column, and those with two (Unicode {u.unidata_version})
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
// Made by scripts/make-utf8-width.py

#pragma once

#include <stdint.h>

namespace utf8 {{

inline constexpr uint32_t kZeroWidth[] = {{ // first << 11 | (last - first)
{lines(zero)}
}};

inline constexpr uint32_t kDoubleWidth[] = {{ // first, last
{lines(wide)}
}};

}} // namespace utf8""")
