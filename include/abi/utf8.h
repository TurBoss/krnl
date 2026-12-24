// UTF-8 text: characters, their conversion from and to UTF-16, and their columns on a terminal
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "abi/utf8_width.h"

#include <stddef.h>
#include <stdint.h>

namespace utf8 {

constexpr uint32_t kInvalid     = ~0u;    // bytes or units that are no character
constexpr uint32_t kReplacement = 0xFFFD; // written for them
constexpr size_t   kMostBytes   = 4;      // of a character

constexpr bool is_tail(char c) { return (static_cast<uint8_t>(c) & 0xC0u) == 0x80u; }
constexpr bool is_control(uint32_t c) { return c < 0x20u || (c >= 0x7Fu && c < 0xA0u); }

// Writes up to kMostBytes, and returns how many.
constexpr size_t encode(uint32_t c, char* out) {
    if (c > 0x10FFFFu) c = kReplacement;
    if (c < 0x80u) return out[0] = static_cast<char>(c), 1;
    const size_t tail = c < 0x800u ? 1 : c < 0x10000u ? 2 : 3;
    out[0] = static_cast<char>((0xF80u >> tail & 0xFFu) | c >> (6 * tail));
    for (size_t i = 1; i <= tail; ++i) out[i] = static_cast<char>(0x80u | (c >> (6 * (tail - i)) & 0x3Fu));
    return tail + 1;
}

// Makes characters of bytes that come one by one.
class Decoder {
public:
    // Calls put(character), with kInvalid for bytes that are not valid.
    template <class Put> constexpr void feed(char byte, Put&& put) {
        const uint32_t b = static_cast<uint8_t>(byte);
        if (left_ != 0 && is_tail(byte)) {
            char_ = char_ << 6 | (b & 0x3Fu);
            if (--left_ == 0) put(char_ >= least_ && char_ <= 0x10FFFFu && (char_ < 0xD800u || char_ > 0xDFFFu) ? char_ : kInvalid);
            return;
        }
        flush(put);
        if (b < 0x80u) return put(b);
        if (b < 0xC2u || b > 0xF4u) return put(kInvalid);
        left_ = b >= 0xF0u ? 3 : b >= 0xE0u ? 2 : 1;
        least_ = left_ == 1 ? 0x80u : left_ == 2 ? 0x800u : 0x10000u;
        char_ = b & (0x3Fu >> left_);
    }
    // At the end of the text
    template <class Put> constexpr void flush(Put&& put) {
        if (left_ != 0) left_ = 0, put(kInvalid);
    }
    constexpr bool pending() const { return left_ != 0; }

private:
    uint32_t char_ = 0, least_ = 0;
    uint8_t  left_ = 0; // bytes to come
};

template <class Put> constexpr void decode(const char* s, size_t n, Put&& put) {
    Decoder d;
    for (size_t i = 0; i < n; ++i) d.feed(s[i], put);
    d.flush(put);
}

// Passes text on that a terminal can show, as put(bytes, count) for each character, with "?" for control characters and what is not valid.
template <class Put> constexpr void printable(const char* s, size_t n, Put&& put) {
    decode(s, n, [&](uint32_t c) {
        char b[kMostBytes]{};
        const size_t bytes = encode(c == kInvalid || is_control(c) ? '?' : c, b);
        put(static_cast<const char*>(b), bytes);
    });
}

// Takes the first character off text that is not empty; kInvalid if it is none.
constexpr uint32_t take(const char*& p, const char* end) {
    Decoder d;
    uint32_t c = kInvalid;
    bool done = false;
    do d.feed(*p++, [&](uint32_t got) { c = got, done = true; }); while (!done && p < end && is_tail(*p));
    return c;
}

// Passes the text on as units of UTF-16; false if it is not valid.
template <class Put> constexpr bool to_utf16(const char* s, size_t n, Put&& put) {
    bool valid = true;
    decode(s, n, [&](uint32_t c) {
        if (c == kInvalid) valid = false;
        else if (c < 0x10000u) put(static_cast<uint16_t>(c));
        else put(static_cast<uint16_t>(0xD800u + ((c - 0x10000u) >> 10))), put(static_cast<uint16_t>(0xDC00u + (c & 0x3FFu)));
    });
    return valid;
}

// Calls put(character) for n units of UTF-16, which at(index) returns.
template <class At, class Put> constexpr void from_utf16(size_t n, At&& at, Put&& put) {
    for (size_t i = 0; i < n; ++i) {
        const uint32_t c = at(i), low = (c & 0xFC00u) == 0xD800u && i + 1 < n ? at(i + 1) : 0u;
        if ((low & 0xFC00u) == 0xDC00u) put(0x10000u + ((c & 0x3FFu) << 10) + (low & 0x3FFu)), ++i;
        else put((c & 0xF800u) == 0xD800u ? kInvalid : c);
    }
}

// --- Columns of a terminal ---

// 0 for combining marks and the like, 2 for the wide characters of East Asia and Emoji
constexpr uint32_t width(uint32_t c) {
    if (c < 0x300u) return 1;
    size_t lo = 0, hi = sizeof(kZeroWidth) / sizeof(kZeroWidth[0]);
    while (lo < hi) {
        const size_t mid = (lo + hi) / 2;
        const uint32_t first = kZeroWidth[mid] >> 11;
        if (c < first) hi = mid;
        else if (c > first + (kZeroWidth[mid] & 0x7FFu)) lo = mid + 1;
        else return 0;
    }
    for (lo = 0, hi = sizeof(kDoubleWidth) / sizeof(kDoubleWidth[0]) / 2; lo < hi;) {
        const size_t mid = (lo + hi) / 2;
        if (c < kDoubleWidth[mid * 2]) hi = mid;
        else if (c > kDoubleWidth[mid * 2 + 1]) lo = mid + 1;
        else return 2;
    }
    return 1;
}

constexpr size_t columns(const char* s, size_t n) {
    size_t sum = 0;
    decode(s, n, [&](uint32_t c) { sum += width(c); });
    return sum;
}

// The bytes of the character at the start of the text, with the marks on it
constexpr size_t next(const char* s, size_t n) {
    size_t i = n != 0;
    for (size_t end = i; end < n; i = end) {
        do ++end; while (end < n && is_tail(s[end]));
        if (is_tail(s[i])) continue;
        if (columns(s + i, end - i) != 0) break;
    }
    return i;
}

// The bytes of the last character of the text, with the marks on it
constexpr size_t last(const char* s, size_t n) {
    size_t i = n;
    while (i > 0) {
        const size_t end = i;
        do --i; while (i > 0 && is_tail(s[i]));
        if (columns(s + i, end - i) != 0) break;
    }
    return n - i;
}

} // namespace utf8
