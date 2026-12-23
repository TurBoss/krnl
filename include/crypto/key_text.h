// 32-byte keys in base64, without table lookups that depend on the key
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

namespace crypto {

constexpr size_t kKeyText = 44;

// All bits set if lo <= x <= hi, for values below 256.
constexpr uint32_t in_range(uint32_t x, uint32_t lo, uint32_t hi) { return ((lo - 1 - x) & (x - hi - 1)) >> 31 ? ~0u : 0u; }

inline void key_to_text(char out[kKeyText], const uint8_t key[32]) {
    for (size_t i = 0; i < kKeyText; ++i) {
        const size_t bit = 6 * i, at = bit / 8;
        const uint32_t w = (at < 32 ? key[at] << 8 : 0u) | (at + 1 < 32 ? key[at + 1] : 0u);
        const uint32_t v = (w >> (10 - bit % 8)) & 63u;
        out[i] = static_cast<char>((in_range(v, 0, 25) & ('A' + v)) | (in_range(v, 26, 51) & ('a' + v - 26)) | (in_range(v, 52, 61) & ('0' + v - 52)) |
                                   (in_range(v, 62, 62) & '+') | (in_range(v, 63, 63) & '/'));
    }
    out[kKeyText - 1] = '=';
}

inline bool key_from_text(uint8_t key[32], const char* s, size_t n) {
    if (n != kKeyText || s[kKeyText - 1] != '=') return false;
    uint32_t acc = 0, bad = 0;
    size_t have = 0, at = 0;
    for (size_t i = 0; i < kKeyText - 1; ++i) {
        const uint32_t c = static_cast<uint8_t>(s[i]);
        const uint32_t upper = in_range(c, 'A', 'Z'), lower = in_range(c, 'a', 'z'), digit = in_range(c, '0', '9'), plus = in_range(c, '+', '+'), slash = in_range(c, '/', '/');
        bad |= ~(upper | lower | digit | plus | slash);
        acc = acc << 6 | ((upper & (c - 'A')) | (lower & (c - 'a' + 26)) | (digit & (c - '0' + 52)) | (plus & 62u) | (slash & 63u));
        have += 6;
        if (have >= 8) have -= 8, key[at++] = static_cast<uint8_t>(acc >> have);
    }
    return !bad && !(acc & 3u);
}

} // namespace crypto
