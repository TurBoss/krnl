// Correctly rounded floating point <-> decimal conversion (strtod/strtof, printf %e/%f/%g/%a)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Decimal arithmetic follows the classic "simple decimal conversion" scheme: the decimal mantissa is
// shifted by powers of two until it lies in [0.5, 1), then exactly 1 + mant_bits binary digits are
// extracted with round-half-even. Inputs longer than kMaxDigits keep a sticky "truncated" flag so
// halfway cases still round correctly. The same exact decimal expansion drives printf output.

#include "fltconv.h"

#include "libc/stdlib.h"

namespace libc_flt {
namespace {

using Word = uintptr_t;
constexpr unsigned kMaxShift = sizeof(Word) * 8u - 4u;

struct Decimal {
    static constexpr int kMaxDigits = 800;
    char d[kMaxDigits];
    int  nd = 0;     // number of digits used
    int  dp = 0;     // decimal point position: value = 0.d[0..nd) * 10^dp
    bool neg = false;
    bool trunc = false; // nonzero digits were discarded past kMaxDigits
};

inline bool is_digit(char c) { return c >= '0' && c <= '9'; }
inline bool is_space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\v' || c == '\f' || c == '\r'; }
inline char lower(char c) { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c; }
inline int hex_val(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

void trim(Decimal& a) {
    while (a.nd > 0 && a.d[a.nd - 1] == '0') --a.nd;
    if (a.nd == 0) a.dp = 0;
}

void assign(Decimal& a, uint64_t v) {
    char buf[24];
    int n = 0;
    while (v > 0) {
        const uint64_t q = v / 10u;
        buf[n++] = static_cast<char>('0' + static_cast<int>(v - q * 10u));
        v = q;
    }
    a.nd = 0;
    while (n > 0) a.d[a.nd++] = buf[--n];
    a.dp = a.nd;
    trim(a);
}

// Multiplies the digit string by 2^k (k <= kMaxShift).
void left_shift(Decimal& a, unsigned k) {
    char tmp[Decimal::kMaxDigits + 24];
    int out = 0; // digits produced least significant first
    Word n = 0;
    for (int r = a.nd - 1; r >= 0; --r) {
        n += static_cast<Word>(a.d[r] - '0') << k;
        const Word q = n / 10u;
        tmp[out++] = static_cast<char>('0' + static_cast<int>(n - q * 10u));
        n = q;
    }
    while (n > 0) {
        const Word q = n / 10u;
        tmp[out++] = static_cast<char>('0' + static_cast<int>(n - q * 10u));
        n = q;
    }
    a.dp += out - a.nd;
    int w = 0;
    for (int i = out - 1; i >= 0; --i) {
        if (w < Decimal::kMaxDigits) a.d[w++] = tmp[i];
        else if (tmp[i] != '0') a.trunc = true;
    }
    a.nd = w;
    trim(a);
}

// Divides the digit string by 2^k (k <= kMaxShift).
void right_shift(Decimal& a, unsigned k) {
    int r = 0, w = 0;
    Word n = 0;
    for (; (n >> k) == 0; ++r) {
        if (r >= a.nd) {
            if (n == 0) { a.nd = 0; return; }
            while ((n >> k) == 0) { n *= 10u; ++r; }
            break;
        }
        n = n * 10u + static_cast<Word>(a.d[r] - '0');
    }
    a.dp -= r - 1;
    const Word mask = (static_cast<Word>(1) << k) - 1u;
    for (; r < a.nd; ++r) {
        const Word dig = n >> k;
        n &= mask;
        a.d[w++] = static_cast<char>('0' + static_cast<int>(dig));
        n = n * 10u + static_cast<Word>(a.d[r] - '0');
    }
    while (n > 0) {
        const Word dig = n >> k;
        n &= mask;
        if (w < Decimal::kMaxDigits) a.d[w++] = static_cast<char>('0' + static_cast<int>(dig));
        else if (dig > 0) a.trunc = true;
        n *= 10u;
    }
    a.nd = w;
    trim(a);
}

void shift(Decimal& a, int k) {
    if (a.nd == 0) return;
    if (k > 0) {
        while (k > static_cast<int>(kMaxShift)) { left_shift(a, kMaxShift); k -= static_cast<int>(kMaxShift); }
        left_shift(a, static_cast<unsigned>(k));
    } else if (k < 0) {
        while (k < -static_cast<int>(kMaxShift)) { right_shift(a, kMaxShift); k += static_cast<int>(kMaxShift); }
        right_shift(a, static_cast<unsigned>(-k));
    }
}

bool should_round_up(const Decimal& a, int nd) {
    if (nd < 0 || nd >= a.nd) return false;
    if (a.d[nd] == '5' && nd + 1 == a.nd) { // exactly halfway: round to even unless digits were dropped
        if (a.trunc) return true;
        return nd > 0 && ((a.d[nd - 1] - '0') & 1) != 0;
    }
    return a.d[nd] >= '5';
}

void round_digits(Decimal& a, int nd) {
    if (nd < 0 || nd >= a.nd) return;
    if (should_round_up(a, nd)) {
        for (int i = nd - 1; i >= 0; --i) {
            if (a.d[i] < '9') {
                ++a.d[i];
                a.nd = i + 1;
                return;
            }
        }
        a.d[0] = '1';
        a.nd = 1;
        ++a.dp;
    } else {
        a.nd = nd;
        trim(a);
    }
}

uint64_t rounded_integer(const Decimal& a) {
    if (a.dp > 20) return ~static_cast<uint64_t>(0);
    uint64_t n = 0;
    int i = 0;
    for (; i < a.dp && i < a.nd; ++i) n = n * 10u + static_cast<uint64_t>(a.d[i] - '0');
    for (; i < a.dp; ++i) n *= 10u;
    if (should_round_up(a, a.dp)) ++n;
    return n;
}

constexpr int kPowTab[] = {1, 3, 6, 9, 13, 16, 19, 23, 26};

uint64_t float_bits(Decimal& d, int mant_bits, int exp_bits, bool* range) {
    const int bias = -((1 << (exp_bits - 1)) - 1);
    const int exp_max = (1 << exp_bits) - 1;
    int exp = 0;
    uint64_t mant = 0;
    bool overflow = false;
    if (d.nd == 0) {
        exp = bias;
    } else if (d.dp > 310) {
        overflow = true;
    } else if (d.dp < -330) {
        exp = bias;
        if (range) *range = true;
    } else {
        while (d.dp > 0) {
            const int n = (d.dp >= static_cast<int>(sizeof(kPowTab) / sizeof(kPowTab[0]))) ? 27 : kPowTab[d.dp];
            shift(d, -n);
            exp += n;
        }
        while (d.dp < 0 || (d.dp == 0 && d.d[0] < '5')) {
            const int n = (-d.dp >= static_cast<int>(sizeof(kPowTab) / sizeof(kPowTab[0]))) ? 27 : kPowTab[-d.dp];
            shift(d, n);
            exp -= n;
        }
        --exp; // [0.5, 1) -> [1, 2)
        if (exp < bias + 1) {
            const int n = bias + 1 - exp;
            shift(d, -n);
            exp += n;
        }
        if (exp - bias >= exp_max) {
            overflow = true;
        } else {
            shift(d, 1 + mant_bits);
            mant = rounded_integer(d);
            if (mant == (static_cast<uint64_t>(2) << mant_bits)) {
                mant >>= 1;
                ++exp;
                if (exp - bias >= exp_max) overflow = true;
            }
            if (!overflow && (mant & (static_cast<uint64_t>(1) << mant_bits)) == 0) {
                exp = bias; // denormal
                if (range && d.nd > 0) *range = true;
            }
            if (!overflow && mant == 0 && range) *range = true;
        }
    }
    if (overflow) {
        mant = 0;
        exp = exp_max + bias;
        if (range) *range = true;
    }
    uint64_t bits = mant & ((static_cast<uint64_t>(1) << mant_bits) - 1u);
    bits |= static_cast<uint64_t>((exp - bias) & exp_max) << mant_bits;
    if (d.neg) bits |= static_cast<uint64_t>(1) << (mant_bits + exp_bits);
    return bits;
}

// Composes mant * 2^e2 (plus a sticky bit for discarded nonzero low bits) rounded to nearest-even.
uint64_t compose_binary(uint64_t mant, int e2, bool sticky, bool neg, int mant_bits, int exp_bits, bool* range) {
    const uint64_t sign = neg ? (static_cast<uint64_t>(1) << (mant_bits + exp_bits)) : 0u;
    if (mant == 0) return sign;
    const int bias = (1 << (exp_bits - 1)) - 1;
    const int exp_max = (1 << exp_bits) - 1;
    while ((mant >> 63) == 0) { mant <<= 1; --e2; }
    int e = e2 + 63;            // unbiased exponent of the leading bit
    const int emin = 1 - bias;  // smallest normal exponent
    int drop = 63 - mant_bits;
    bool denorm = false;
    if (e < emin) {
        drop += emin - e;
        e = emin;
        denorm = true;
    }
    uint64_t m;
    if (drop >= 65) {
        m = 0;
        if (range) *range = true;
    } else {
        uint64_t rem, half;
        if (drop == 64) {
            m = 0;
            rem = mant;
            half = static_cast<uint64_t>(1) << 63;
        } else {
            m = mant >> drop;
            rem = mant & ((static_cast<uint64_t>(1) << drop) - 1u);
            half = static_cast<uint64_t>(1) << (drop - 1);
        }
        const bool up = rem > half || (rem == half && (sticky || (m & 1u) != 0));
        if ((rem != 0 || sticky) && denorm && range) *range = true;
        if (up) ++m;
    }
    if (m == (static_cast<uint64_t>(2) << mant_bits)) {
        m >>= 1;
        ++e;
    }
    int biased = ((m >> mant_bits) & 1u) ? e + bias : 0;
    if (biased >= exp_max) {
        if (range) *range = true;
        return sign | (static_cast<uint64_t>(exp_max) << mant_bits);
    }
    if (m == 0 && range) *range = true;
    return sign | (m & ((static_cast<uint64_t>(1) << mant_bits) - 1u)) |
           (static_cast<uint64_t>(biased) << mant_bits);
}

bool match_word(const char* s, const char* w) {
    for (; *w; ++s, ++w) {
        if (lower(*s) != *w) return false;
    }
    return true;
}

} // namespace

FmtBuf::~FmtBuf() {
    if (p != inl) free(p);
}

void FmtBuf::push(char c) {
    if (len + 1 >= cap) {
        const size_t ncap = cap * 2u;
        char* np = static_cast<char*>(malloc(ncap));
        if (!np) { oom = true; return; }
        for (size_t i = 0; i < len; ++i) np[i] = p[i];
        if (p != inl) free(p);
        p = np;
        cap = ncap;
    }
    p[len++] = c;
}

void FmtBuf::push_n(char c, size_t n) {
    for (size_t i = 0; i < n; ++i) push(c);
}

uint64_t parse_binary(const char* nptr, char** end, int mant_bits, int exp_bits, bool* range) {
    const char* s = nptr;
    while (is_space(*s)) ++s;
    bool neg = false;
    if (*s == '+' || *s == '-') { neg = (*s == '-'); ++s; }
    const uint64_t sign = neg ? (static_cast<uint64_t>(1) << (mant_bits + exp_bits)) : 0u;
    const uint64_t exp_all = static_cast<uint64_t>((1 << exp_bits) - 1) << mant_bits;

    if (match_word(s, "inf")) {
        s += match_word(s, "infinity") ? 8 : 3;
        if (end) *end = const_cast<char*>(s);
        return sign | exp_all;
    }
    if (match_word(s, "nan")) {
        s += 3;
        if (*s == '(') {
            const char* q = s + 1;
            while (is_digit(*q) || (lower(*q) >= 'a' && lower(*q) <= 'z') || *q == '_') ++q;
            if (*q == ')') s = q + 1;
        }
        if (end) *end = const_cast<char*>(s);
        return sign | exp_all | (static_cast<uint64_t>(1) << (mant_bits - 1));
    }

    if (s[0] == '0' && lower(s[1]) == 'x' &&
        (hex_val(s[2]) >= 0 || (s[2] == '.' && hex_val(s[3]) >= 0))) {
        s += 2;
        uint64_t mant = 0;
        int e2 = 0;
        bool sticky = false, dot = false;
        for (;; ++s) {
            if (*s == '.') {
                if (dot) break;
                dot = true;
                continue;
            }
            const int v = hex_val(*s);
            if (v < 0) break;
            if ((mant >> 60) == 0) {
                mant = (mant << 4) | static_cast<uint64_t>(v);
                if (dot) e2 -= 4;
            } else {
                if (v) sticky = true;
                if (!dot) e2 += 4;
            }
        }
        if (lower(*s) == 'p') {
            const char* q = s + 1;
            bool eneg = false;
            if (*q == '+' || *q == '-') { eneg = (*q == '-'); ++q; }
            if (is_digit(*q)) {
                int ev = 0;
                for (; is_digit(*q); ++q) if (ev < 100000) ev = ev * 10 + (*q - '0');
                e2 += eneg ? -ev : ev;
                s = q;
            }
        }
        if (end) *end = const_cast<char*>(s);
        return compose_binary(mant, e2, sticky, neg, mant_bits, exp_bits, range);
    }

    Decimal d;
    d.neg = neg;
    bool dot = false, digits = false;
    for (;; ++s) {
        if (*s == '.') {
            if (dot) break;
            dot = true;
            d.dp = d.nd;
            continue;
        }
        if (!is_digit(*s)) break;
        digits = true;
        if (*s == '0' && d.nd == 0) { --d.dp; continue; }
        if (d.nd < Decimal::kMaxDigits) d.d[d.nd++] = *s;
        else if (*s != '0') d.trunc = true;
    }
    if (!digits) {
        if (end) *end = const_cast<char*>(nptr);
        return 0;
    }
    if (!dot) d.dp = d.nd;
    if (lower(*s) == 'e') {
        const char* q = s + 1;
        bool eneg = false;
        if (*q == '+' || *q == '-') { eneg = (*q == '-'); ++q; }
        if (is_digit(*q)) {
            int ev = 0;
            for (; is_digit(*q); ++q) if (ev < 10000) ev = ev * 10 + (*q - '0');
            d.dp += eneg ? -ev : ev;
            s = q;
        }
    }
    if (end) *end = const_cast<char*>(s);
    if (d.nd == 0) return sign;
    return float_bits(d, mant_bits, exp_bits, range);
}

double parse_double(const char* s, char** end, bool* range) {
    const uint64_t bits = parse_binary(s, end, 52, 11, range);
    double v;
    __builtin_memcpy(&v, &bits, sizeof(v));
    return v;
}

float parse_float(const char* s, char** end, bool* range) {
    const uint32_t bits = static_cast<uint32_t>(parse_binary(s, end, 23, 8, range));
    float v;
    __builtin_memcpy(&v, &bits, sizeof(v));
    return v;
}

namespace {

void emit_exponent(FmtBuf& out, int x, char e_char, int min_digits) {
    out.push(e_char);
    out.push(x < 0 ? '-' : '+');
    unsigned ux = static_cast<unsigned>(x < 0 ? -x : x);
    char buf[12];
    int n = 0;
    while (ux > 0) { buf[n++] = static_cast<char>('0' + ux % 10u); ux /= 10u; }
    while (n < min_digits) buf[n++] = '0';
    while (n > 0) out.push(buf[--n]);
}

// Exact %e/%f/%g body for a finite non-negative value already expanded into d.
void emit_fixed(FmtBuf& out, const Decimal& d, int prec, bool alt) {
    if (d.dp > 0) {
        for (int i = 0; i < d.dp; ++i) out.push(i < d.nd ? d.d[i] : '0');
    } else {
        out.push('0');
    }
    if (prec > 0 || alt) out.push('.');
    for (int i = 1; i <= prec; ++i) {
        const int j = d.dp + i - 1;
        out.push((j >= 0 && j < d.nd) ? d.d[j] : '0');
    }
}

void emit_sci(FmtBuf& out, const Decimal& d, int prec, bool alt, char e_char) {
    out.push(d.nd > 0 ? d.d[0] : '0');
    if (prec > 0 || alt) out.push('.');
    for (int i = 1; i <= prec; ++i) out.push(i < d.nd ? d.d[i] : '0');
    emit_exponent(out, d.nd > 0 ? d.dp - 1 : 0, e_char, 2);
}

void emit_hex(FmtBuf& out, uint64_t mant, int exp2, bool normal, int prec, bool alt, bool upper) {
    // value = lead.frac * 2^exp2 with 52 fraction bits (13 hex digits)
    uint64_t frac = mant & ((static_cast<uint64_t>(1) << 52) - 1u);
    unsigned lead = normal ? 1u : 0u;
    if (prec >= 0 && prec < 13) {
        const int drop = (13 - prec) * 4;
        const uint64_t rem = frac & ((static_cast<uint64_t>(1) << drop) - 1u);
        const uint64_t half = static_cast<uint64_t>(1) << (drop - 1);
        frac >>= drop;
        if (rem > half || (rem == half && (frac & 1u))) {
            ++frac;
            if (frac >> (prec * 4)) { // carry into the leading digit
                frac &= (static_cast<uint64_t>(1) << (prec * 4)) - 1u;
                ++lead;
            }
        }
    }
    const char* digs = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    out.push(static_cast<char>('0' + lead));
    int ndig = (prec >= 0 && prec < 13) ? prec : 13;
    if (prec < 0) {
        while (ndig > 0 && ((frac >> ((13 - ndig) * 4)) & 0xFu) == 0) --ndig;
    }
    if (ndig > 0 || alt || prec > 0) out.push('.');
    const int width = (prec >= 0 && prec < 13) ? prec : 13;
    for (int i = 0; i < ndig; ++i) out.push(digs[(frac >> ((width - 1 - i) * 4)) & 0xFu]);
    for (int i = 13; prec > 13 && i < prec; ++i) out.push('0');
    emit_exponent(out, exp2, upper ? 'P' : 'p', 1);
}

} // namespace

void format_double(FmtBuf& out, double v, char spec, int prec, bool alt, bool plus, bool space,
                   size_t* prefix_len) {
    uint64_t bits;
    __builtin_memcpy(&bits, &v, sizeof(bits));
    const bool neg = (bits >> 63) != 0;
    const int bexp = static_cast<int>((bits >> 52) & 0x7FFu);
    const uint64_t mant = bits & ((static_cast<uint64_t>(1) << 52) - 1u);
    const bool upper = (spec == 'E' || spec == 'F' || spec == 'G' || spec == 'A');

    if (neg) out.push('-');
    else if (plus) out.push('+');
    else if (space) out.push(' ');
    *prefix_len = out.len;

    if (bexp == 0x7FF) {
        const char* w = (mant != 0) ? (upper ? "NAN" : "nan") : (upper ? "INF" : "inf");
        while (*w) out.push(*w++);
        *prefix_len = 0; // never zero-pad inf/nan
        return;
    }

    if (spec == 'a' || spec == 'A') {
        out.push('0');
        out.push(upper ? 'X' : 'x');
        *prefix_len = out.len;
        if (bexp == 0 && mant == 0) {
            emit_hex(out, 0, 0, false, prec, alt, upper);
        } else {
            emit_hex(out, mant, bexp ? bexp - 1023 : -1022, bexp != 0, prec, alt, upper);
        }
        return;
    }

    Decimal d;
    if (bexp != 0 || mant != 0) {
        assign(d, bexp ? (mant | (static_cast<uint64_t>(1) << 52)) : mant);
        shift(d, (bexp ? bexp : 1) - 1075);
    }
    if (prec < 0) prec = 6;

    if (spec == 'f' || spec == 'F') {
        round_digits(d, d.dp + prec);
        emit_fixed(out, d, prec, alt);
    } else if (spec == 'e' || spec == 'E') {
        round_digits(d, prec + 1);
        emit_sci(out, d, prec, alt, upper ? 'E' : 'e');
    } else { // g / G
        const int p = (prec == 0) ? 1 : prec;
        round_digits(d, p);
        const int x = (d.nd > 0) ? d.dp - 1 : 0;
        const size_t body = out.len;
        bool sci;
        if (p > x && x >= -4) {
            emit_fixed(out, d, p - 1 - x, alt);
            sci = false;
        } else {
            emit_sci(out, d, p - 1, alt, upper ? 'E' : 'e');
            sci = true;
        }
        if (!alt) {
            // Strip trailing fraction zeros (and the point) from the mantissa part.
            size_t mant_end = out.len;
            if (sci) {
                while (mant_end > body && out.p[mant_end - 1] != 'e' && out.p[mant_end - 1] != 'E') --mant_end;
                --mant_end; // index of the exponent character
            }
            bool has_dot = false;
            for (size_t i = body; i < mant_end; ++i) if (out.p[i] == '.') has_dot = true;
            if (has_dot) {
                size_t cut = mant_end;
                while (cut > body && out.p[cut - 1] == '0') --cut;
                if (cut > body && out.p[cut - 1] == '.') --cut;
                const size_t removed = mant_end - cut;
                for (size_t i = mant_end; i < out.len; ++i) out.p[i - removed] = out.p[i];
                out.len -= removed;
            }
        }
    }
}

} // namespace libc_flt
