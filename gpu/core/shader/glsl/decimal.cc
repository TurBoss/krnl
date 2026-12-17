// Decimal to binary conversion of double constants, rounded correctly
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "core/shader/glsl/internal.h"
#include "core/shader/fmath.h"

namespace gpu::shader::glsl {
namespace {

// Unsigned integer, lowest word first, the highest one not 0
struct Big {
    Vec<uint32_t> w;

    void mul_add(uint32_t m, uint32_t a) {
        uint64_t c = a;
        for (uint32_t& x : w) c += uint64_t{x} * m, x = static_cast<uint32_t>(c), c >>= 32;
        if (c) w.push(static_cast<uint32_t>(c));
    }
    void pow10(int32_t n) {
        for (; n >= 9; n -= 9) mul_add(1000000000, 0);
        for (; n > 0; --n) mul_add(10, 0);
    }
    int32_t bits() const { return w.empty() ? 0 : static_cast<int32_t>(w.size() * 32) - __builtin_clz(w.back()); }
    void shl(uint32_t n) {
        const uint32_t s = n % 32;
        if (s) {
            uint32_t c = 0;
            for (uint32_t& x : w) {
                const uint32_t h = x >> (32 - s);
                x = x << s | c, c = h;
            }
            if (c) w.push(c);
        }
        const size_t k = n / 32, o = w.size();
        w.resize(o + k);
        for (size_t i = w.size(); k && i-- > 0;) w[i] = i >= k ? w[i - k] : 0;
    }
    bool less(const Big& o) const {
        if (w.size() != o.w.size()) return w.size() < o.w.size();
        for (size_t i = w.size(); i-- > 0;)
            if (w[i] != o.w[i]) return w[i] < o.w[i];
        return false;
    }
    void sub(const Big& o) {
        uint64_t borrow = 0;
        for (size_t i = 0; i < w.size(); ++i) {
            const uint64_t d = uint64_t{w[i]} - (i < o.w.size() ? o.w[i] : 0) - borrow;
            w[i] = static_cast<uint32_t>(d), borrow = d >> 63;
        }
        while (!w.empty() && !w.back()) w.pop();
    }
};

} // namespace

// s: digits with an optional point, then an optional exponent; what follows ends the number
double parse_double(const char* s) {
    constexpr uint32_t kDigits = 800; // more than any halfway point between two doubles has, the rest only counts as not zero
    Big num, den;
    int32_t exp = 0;
    uint32_t n = 0;
    bool frac = false, rest = false;
    for (; (*s >= '0' && *s <= '9') || (*s == '.' && !frac); ++s) {
        if (*s == '.') {
            frac = true;
            continue;
        }
        const uint32_t d = static_cast<uint32_t>(*s - '0');
        if (n < kDigits) {
            if (n || d) num.w.empty() ? (void)num.w.push(d) : num.mul_add(10, d), ++n;
            exp -= frac;
        } else {
            rest |= d != 0, exp += !frac;
        }
    }
    if (*s == 'e' || *s == 'E') {
        const bool neg = *++s == '-';
        if (*s == '+' || *s == '-') ++s;
        int32_t e = 0;
        for (; *s >= '0' && *s <= '9'; ++s)
            if (e < 100000) e = e * 10 + (*s - '0');
        exp += neg ? -e : e;
    }
    if (num.w.empty() || static_cast<int32_t>(n) + exp < -330) return 0.0;
    if (static_cast<int32_t>(n) + exp > 310) return fmath::from_dbits(uint64_t{0x7ff} << 52);
    if (rest) num.mul_add(10, 1), --exp;
    (void)den.w.push(1);
    if (exp > 0) num.pow10(exp);
    else den.pow10(-exp);
    // 64 bits of the quotient, scaled to [1, 2) * 2^e
    int32_t e = num.bits() - den.bits();
    if (e > 0) den.shl(static_cast<uint32_t>(e));
    else num.shl(static_cast<uint32_t>(-e));
    if (num.less(den)) num.shl(1), --e;
    uint64_t q = 0;
    for (uint32_t i = 0; i < 64; ++i) {
        q <<= 1;
        if (!num.less(den)) num.sub(den), q |= 1;
        num.shl(1);
    }
    uint32_t drop = e < -1022 ? static_cast<uint32_t>(11 - 1022 - e) : 11; // denormals keep fewer bits
    if (drop > 64) return 0.0;
    uint64_t m = drop < 64 ? q >> drop : 0;
    const uint64_t half = uint64_t{1} << (drop - 1), low = drop < 64 ? q & (2 * half - 1) : q;
    if (low > half || (low == half && (!num.w.empty() || (m & 1)))) ++m;
    if (e >= -1022) m += static_cast<uint64_t>(e + 1022) << 52; // the implicit bit adds the last 1 of the exponent
    return fmath::from_dbits(m > uint64_t{0x7ff} << 52 ? uint64_t{0x7ff} << 52 : m);
}

} // namespace gpu::shader::glsl
