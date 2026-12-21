// Minimal freestanding dynamic string class for kernel formatting
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

#include "pmm.h"

namespace kern {

// Freestanding printf-style formatter emitting into any callable `emit(const char*, size_t)`.
// Supports flags ('-', '0', '#'), width (decimal or '*'), precision ('.digits' or '.*'),
// length modifiers ('hh', 'h', 'l', 'll', 'z'), and conversions (%s, %c, %d, %i, %u, %x, %X, %p, %%).
template <typename Emit>
inline void vformat(Emit&& emit, const char* pattern, va_list ap) {
    if (!pattern) return;
    auto emit_pad = [&](char pad, size_t n) {
        char buf[16];
        for (size_t i = 0; i < sizeof(buf); ++i) buf[i] = pad;
        while (n > 0) {
            const size_t chunk = n < sizeof(buf) ? n : sizeof(buf);
            emit(buf, chunk);
            n -= chunk;
        }
    };
    auto format_uint = [&](uint64_t v, char* out) -> size_t {
        size_t n = 0;
        if (v == 0) {
            out[n++] = '0';
            return n;
        }
        // Avoid __udivdi3/__umoddi3 on 32-bit freestanding targets.
        while (v > 0xFFFFFFFFULL) {
            uint64_t q = 0;
            uint32_t rem = 0;
            for (int bit = 63; bit >= 0; --bit) {
                rem = (rem << 1) | static_cast<uint32_t>((v >> bit) & 1u);
                if (rem >= 10u) {
                    rem -= 10u;
                    q |= (1ULL << bit);
                }
            }
            out[n++] = static_cast<char>('0' + rem);
            v = q;
        }
        uint32_t v32 = static_cast<uint32_t>(v);
        while (v32 > 0) {
            out[n++] = static_cast<char>('0' + (v32 % 10u));
            v32 /= 10u;
        }
        for (size_t i = 0; i < n / 2; ++i) {
            const char t = out[i];
            out[i] = out[n - 1 - i];
            out[n - 1 - i] = t;
        }
        return n;
    };
    auto format_hex = [&](uint64_t v, bool upper, char* out) -> size_t {
        const char* digits = upper ? "0123456789ABCDEF" : "0123456789abcdef";
        size_t n = 0;
        bool started = false;
        for (int s = 60; s >= 0; s -= 4) {
            const uint32_t d = static_cast<uint32_t>((v >> s) & 0xFu);
            if (d != 0 || started || s == 0) {
                out[n++] = digits[d];
                started = true;
            }
        }
        return n;
    };
    auto emit_num = [&](const char* prefix, size_t prefix_len, const char* num, size_t num_len,
                        size_t width, bool left, bool zero_pad) {
        const size_t total = prefix_len + num_len;
        const size_t pad_len = (width > total) ? (width - total) : 0;
        if (!left && !zero_pad && pad_len > 0) emit_pad(' ', pad_len);
        if (prefix_len > 0) emit(prefix, prefix_len);
        if (!left && zero_pad && pad_len > 0) emit_pad('0', pad_len);
        emit(num, num_len);
        if (left && pad_len > 0) emit_pad(' ', pad_len);
    };

    size_t lit_start = 0;
    size_t i = 0;
    while (pattern[i] != '\0') {
        if (pattern[i] != '%') {
            ++i;
            continue;
        }
        if (i > lit_start) emit(pattern + lit_start, i - lit_start);
        ++i;
        if (pattern[i] == '\0') {
            lit_start = i;
            break;
        }
        if (pattern[i] == '%') {
            const char pct = '%';
            emit(&pct, 1);
            ++i;
            lit_start = i;
            continue;
        }

        bool left = false;
        bool zero_pad = false;
        bool alt = false;
        for (;;) {
            if (pattern[i] == '-') { left = true; ++i; }
            else if (pattern[i] == '0') { zero_pad = true; ++i; }
            else if (pattern[i] == '#') { alt = true; ++i; }
            else break;
        }
        if (left) zero_pad = false;

        size_t width = 0;
        if (pattern[i] == '*') {
            int w = va_arg(ap, int);
            if (w < 0) {
                left = true;
                zero_pad = false;
                width = static_cast<size_t>(-w);
            } else {
                width = static_cast<size_t>(w);
            }
            ++i;
        } else {
            while (pattern[i] >= '0' && pattern[i] <= '9') {
                width = width * 10u + static_cast<size_t>(pattern[i] - '0');
                ++i;
            }
        }

        bool has_prec = false;
        size_t prec = 0;
        if (pattern[i] == '.') {
            has_prec = true;
            ++i;
            if (pattern[i] == '*') {
                int p = va_arg(ap, int);
                if (p < 0) has_prec = false;
                else prec = static_cast<size_t>(p);
                ++i;
            } else {
                while (pattern[i] >= '0' && pattern[i] <= '9') {
                    prec = prec * 10u + static_cast<size_t>(pattern[i] - '0');
                    ++i;
                }
            }
        }

        int lcount = 0;
        bool is_size = false;
        if (pattern[i] == 'z') {
            is_size = true;
            ++i;
        } else if (pattern[i] == 'h') {
            ++i;
            if (pattern[i] == 'h') ++i;
        } else {
            while (pattern[i] == 'l') { ++lcount; ++i; }
        }

        if (pattern[i] == '\0') {
            lit_start = i;
            break;
        }

        const char spec = pattern[i++];
        lit_start = i;
        switch (spec) {
            case 's': {
                const char* s = va_arg(ap, const char*);
                if (!s) s = "(null)";
                size_t n = 0;
                while (s[n] != '\0' && (!has_prec || n < prec)) ++n;
                const size_t pad_len = (width > n) ? (width - n) : 0;
                if (!left && pad_len > 0) emit_pad(' ', pad_len);
                if (n > 0) emit(s, n);
                if (left && pad_len > 0) emit_pad(' ', pad_len);
                break;
            }
            case 'c': {
                const char c = static_cast<char>(va_arg(ap, int));
                const size_t pad_len = (width > 1) ? (width - 1) : 0;
                if (!left && pad_len > 0) emit_pad(' ', pad_len);
                emit(&c, 1);
                if (left && pad_len > 0) emit_pad(' ', pad_len);
                break;
            }
            case 'u': {
                uint64_t v = 0;
                if (is_size) v = va_arg(ap, size_t);
                else if (lcount >= 2) v = va_arg(ap, unsigned long long);
                else if (lcount == 1) v = va_arg(ap, unsigned long);
                else v = va_arg(ap, unsigned int);
                char tmp[24];
                const size_t n = format_uint(v, tmp);
                emit_num("", 0, tmp, n, width, left, zero_pad);
                break;
            }
            case 'd':
            case 'i': {
                int64_t v = 0;
                if (is_size) v = va_arg(ap, ptrdiff_t);
                else if (lcount >= 2) v = va_arg(ap, long long);
                else if (lcount == 1) v = va_arg(ap, long);
                else v = va_arg(ap, int);
                char tmp[24];
                if (v < 0) {
                    const uint64_t mag = static_cast<uint64_t>(-(v + 1)) + 1u;
                    const size_t n = format_uint(mag, tmp);
                    emit_num("-", 1, tmp, n, width, left, zero_pad);
                } else {
                    const size_t n = format_uint(static_cast<uint64_t>(v), tmp);
                    emit_num("", 0, tmp, n, width, left, zero_pad);
                }
                break;
            }
            case 'x':
            case 'X': {
                uint64_t v = 0;
                if (is_size) v = va_arg(ap, size_t);
                else if (lcount >= 2) v = va_arg(ap, unsigned long long);
                else if (lcount == 1) v = va_arg(ap, unsigned long);
                else v = va_arg(ap, unsigned int);
                char tmp[16];
                const bool upper = (spec == 'X');
                const size_t n = format_hex(v, upper, tmp);
                const char* prefix = (alt && v != 0) ? (upper ? "0X" : "0x") : "";
                emit_num(prefix, (alt && v != 0) ? 2u : 0u, tmp, n, width, left, zero_pad);
                break;
            }
            case 'p': {
                const uint64_t v = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(va_arg(ap, const void*)));
                char tmp[16];
                const size_t n = format_hex(v, false, tmp);
                emit_num("0x", 2, tmp, n, width, left, zero_pad);
                break;
            }
            default: {
                const char unknown[2] = {'%', spec};
                emit(unknown, 2);
                break;
            }
        }
    }
    if (i > lit_start) emit(pattern + lit_start, i - lit_start);
}

// Freestanding dynamic string with 64-byte Small String Optimization (SSO)
// and automatic page-backed heap growth via kern::Pmm.
class String {
public:
    static constexpr size_t kSsoCap = 64;

    static void set_allocator(Pmm* pmm, uintptr_t phys_direct_base = 0) {
        pmm_ = pmm;
        phys_direct_base_ = phys_direct_base;
    }

    static uintptr_t phys_direct_base() { return phys_direct_base_; }

    String() {
        sso_[0] = '\0';
        data_ = sso_;
        len_ = 0;
        cap_ = kSsoCap;
        heap_pa_ = 0;
        heap_pages_ = 0;
    }

    explicit String(const char* s) : String() {
        if (s) append(s);
    }

    String(const char* s, size_t n) : String() {
        if (s && n > 0) append(s, n);
    }

    String(const String& other) : String() {
        if (other.len_ > 0) append(other.data_, other.len_);
    }

    String(String&& other) noexcept : String() {
        move_from(other);
    }

    ~String() {
        release_heap();
    }

    String& operator=(const String& other) {
        if (this != &other) {
            clear();
            if (other.len_ > 0) append(other.data_, other.len_);
        }
        return *this;
    }

    String& operator=(String&& other) noexcept {
        if (this != &other) {
            release_heap();
            move_from(other);
        }
        return *this;
    }

    const char* c_str() const { return data_; }
    const char* data() const { return data_; }
    char* data() { return data_; }
    size_t size() const { return len_; }
    size_t length() const { return len_; }
    size_t capacity() const { return cap_; }
    bool empty() const { return len_ == 0; }
    char operator[](size_t i) const { return data_[i]; }
    char& operator[](size_t i) { return data_[i]; }

    void clear() {
        len_ = 0;
        data_[0] = '\0';
    }

    void reset() {
        release_heap();
        data_ = sso_;
        sso_[0] = '\0';
        len_ = 0;
        cap_ = kSsoCap;
    }

    void set_size(size_t n) {
        if (n >= cap_) n = cap_ - 1;
        len_ = n;
        data_[len_] = '\0';
    }

    bool assign(const char* s, size_t n) {
        clear();
        if (!s || n == 0) return true;
        if (!reserve(n)) return false;
        for (size_t i = 0; i < n; ++i) data_[i] = s[i];
        len_ = n;
        data_[len_] = '\0';
        return true;
    }

    bool reserve(size_t needed_chars) {
        const size_t req = needed_chars + 1; // +1 for NUL terminator
        if (req <= cap_) return true;
        if (!pmm_) return false;

        // Grow geometrically (at least 1 page).
        size_t new_bytes = (cap_ < Pmm::kPageSize) ? Pmm::kPageSize : (cap_ * 2);
        while (new_bytes < req) new_bytes *= 2;
        const size_t new_pages = (new_bytes + Pmm::kPageSize - 1) / Pmm::kPageSize;

        const hal::PhysAddr new_pa = pmm_->alloc_contiguous(new_pages);
        if (new_pa == 0) return false;
#if __SIZEOF_POINTER__ == 4
        if (new_pa + static_cast<uint64_t>(new_pages) * Pmm::kPageSize > 0xFFFFFFFFULL) {
            pmm_->free_contiguous(new_pa, new_pages);
            return false;
        }
#endif
        char* new_buf = reinterpret_cast<char*>(phys_direct_base_ + static_cast<uintptr_t>(new_pa));
        for (size_t i = 0; i < len_; ++i) new_buf[i] = data_[i];
        new_buf[len_] = '\0';

        release_heap();
        data_ = new_buf;
        cap_ = new_pages * Pmm::kPageSize;
        heap_pa_ = new_pa;
        heap_pages_ = new_pages;
        return true;
    }

    void push_back(char c) {
        if (!reserve(len_ + 1)) return;
        data_[len_++] = c;
        data_[len_] = '\0';
    }

    void append(const char* s, size_t n) {
        if (!s || n == 0) return;
        if (!reserve(len_ + n)) {
            if (len_ + 1 >= cap_) return;
            n = cap_ - 1 - len_;
        }
        for (size_t i = 0; i < n; ++i) data_[len_ + i] = s[i];
        len_ += n;
        data_[len_] = '\0';
    }

    void append(const char* s) {
        if (!s) return;
        size_t n = 0;
        while (s[n] != '\0') ++n;
        append(s, n);
    }

    void append(const String& other) {
        append(other.data_, other.len_);
    }

    String& operator+=(char c) { push_back(c); return *this; }
    String& operator+=(const char* s) { append(s); return *this; }
    String& operator+=(const String& other) { append(other); return *this; }

    void append_uint(uint64_t v, size_t min_width = 0, char pad = ' ') {
        char tmp[24];
        size_t n = 0;
        if (v == 0) {
            tmp[n++] = '0';
        } else {
            // Avoid __udivdi3/__umoddi3 on 32-bit freestanding targets.
            while (v > 0xFFFFFFFFULL) {
                uint64_t q = 0;
                uint32_t rem = 0;
                for (int bit = 63; bit >= 0; --bit) {
                    rem = (rem << 1) | static_cast<uint32_t>((v >> bit) & 1u);
                    if (rem >= 10u) {
                        rem -= 10u;
                        q |= (1ULL << bit);
                    }
                }
                tmp[n++] = static_cast<char>('0' + rem);
                v = q;
            }
            uint32_t v32 = static_cast<uint32_t>(v);
            while (v32 > 0) {
                tmp[n++] = static_cast<char>('0' + (v32 % 10u));
                v32 /= 10u;
            }
            for (size_t i = 0; i < n / 2; ++i) {
                const char t = tmp[i];
                tmp[i] = tmp[n - 1 - i];
                tmp[n - 1 - i] = t;
            }
        }
        while (n < min_width) { push_back(pad); --min_width; }
        append(tmp, n);
    }

    void append_int(int64_t v, size_t min_width = 0, char pad = ' ') {
        if (v < 0) {
            push_back('-');
            if (min_width > 0) --min_width;
            append_uint(static_cast<uint64_t>(-(v + 1)) + 1u, min_width, pad);
        } else {
            append_uint(static_cast<uint64_t>(v), min_width, pad);
        }
    }

    void append_hex(uint64_t v, bool with_prefix = true, size_t min_width = 0, char pad = '0') {
        static constexpr char kHex[] = "0123456789abcdef";
        if (with_prefix) append("0x", 2);
        char tmp[16];
        size_t n = 0;
        bool started = false;
        for (int s = 60; s >= 0; s -= 4) {
            const uint32_t d = static_cast<uint32_t>((v >> s) & 0xFu);
            if (d != 0 || started || s == 0) {
                tmp[n++] = kHex[d];
                started = true;
            }
        }
        while (n < min_width) { push_back(pad); --min_width; }
        append(tmp, n);
    }

    // Minimal printf-style formatter delegating to kern::vformat.
    [[gnu::format(printf, 2, 3)]] void fmt(const char* pattern, ...) {
        if (!pattern) return;
        va_list ap;
        va_start(ap, pattern);
        vformat([this](const char* s, size_t n) { append(s, n); }, pattern, ap);
        va_end(ap);
    }

private:
    void release_heap() {
        if (heap_pa_ != 0 && heap_pages_ != 0 && pmm_) {
            pmm_->free_contiguous(heap_pa_, heap_pages_);
        }
        heap_pa_ = 0;
        heap_pages_ = 0;
    }

    void move_from(String& other) {
        if (other.heap_pa_ != 0) {
            data_ = other.data_;
            len_ = other.len_;
            cap_ = other.cap_;
            heap_pa_ = other.heap_pa_;
            heap_pages_ = other.heap_pages_;
            other.data_ = other.sso_;
            other.sso_[0] = '\0';
            other.len_ = 0;
            other.cap_ = kSsoCap;
            other.heap_pa_ = 0;
            other.heap_pages_ = 0;
        } else {
            for (size_t i = 0; i <= other.len_; ++i) sso_[i] = other.sso_[i];
            data_ = sso_;
            len_ = other.len_;
            cap_ = kSsoCap;
            heap_pa_ = 0;
            heap_pages_ = 0;
            other.len_ = 0;
            other.sso_[0] = '\0';
        }
    }

    static inline Pmm* pmm_ = nullptr;
    static inline uintptr_t phys_direct_base_ = 0;

    char sso_[kSsoCap];
    char* data_;
    size_t len_;
    size_t cap_;
    hal::PhysAddr heap_pa_;
    size_t heap_pages_;
};

} // namespace kern
