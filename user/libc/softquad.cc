// Soft-float binary128 long double helpers the compiler calls on 64-bit targets without quad hardware
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include <stdint.h>

#if (__SIZEOF_LONG_DOUBLE__ == 16 && __LDBL_MANT_DIG__ == 113) || defined(SOFTQUAD_HOST_TEST)

namespace {

// Right shift of the 128-bit hi:lo by s (1..127) to 64 bits, rounding to nearest, ties to even.
uint64_t shr_rne(uint64_t hi, uint64_t lo, unsigned s) {
    uint64_t q, rem_hi, rem_lo, half_hi, half_lo;
    if (s < 64) {
        q = (hi << (64 - s)) | (lo >> s);
        rem_hi = 0, rem_lo = lo & ((uint64_t{1} << s) - 1u);
        half_hi = 0, half_lo = uint64_t{1} << (s - 1u);
    } else if (s == 64) {
        q = hi;
        rem_hi = 0, rem_lo = lo;
        half_hi = 0, half_lo = uint64_t{1} << 63;
    } else {
        const unsigned t = s - 64;
        q = hi >> t;
        rem_hi = hi & ((uint64_t{1} << t) - 1u), rem_lo = lo;
        half_hi = uint64_t{1} << (t - 1u), half_lo = 0;
    }
    const bool above = rem_hi > half_hi || (rem_hi == half_hi && rem_lo > half_lo);
    const bool tie = rem_hi == half_hi && rem_lo == half_lo;
    return (above || (tie && (q & 1u))) ? q + 1u : q;
}

// hi/lo are the upper and lower 64 bits of an IEEE binary128 value.
uint64_t quad_bits_to_double_bits(uint64_t hi, uint64_t lo) {
    const uint64_t sign = hi & (uint64_t{1} << 63);
    const int32_t exp = static_cast<int32_t>((hi >> 48) & 0x7fffu);
    const uint64_t mant_hi = hi & ((uint64_t{1} << 48) - 1u);
    if (exp == 0x7fff) {
        const bool nan = mant_hi || lo;
        return sign | (uint64_t{0x7ff} << 52) | (nan ? ((mant_hi << 4) | (lo >> 60) | (uint64_t{1} << 51)) : 0u);
    }
    if (exp == 0) return sign; // quad subnormals are far below the double range
    const uint64_t sig_hi = mant_hi | (uint64_t{1} << 48);
    const int32_t e = exp - 16383 + 1023;
    if (e >= 0x7ff) return sign | (uint64_t{0x7ff} << 52);
    if (e >= 1) {
        // A carry out of the 53-bit significand moves into the exponent, up to infinity.
        const uint64_t r = shr_rne(sig_hi, lo, 60);
        return sign | ((static_cast<uint64_t>(e) << 52) + (r - (uint64_t{1} << 52)));
    }
    const unsigned s = static_cast<unsigned>(61 - e);
    return sign | (s > 113u ? 0u : shr_rne(sig_hi, lo, s));
}

// The upper and lower 64 bits of the binary128 value equal to a double: every double has one.
void double_bits_to_quad_bits(uint64_t d, uint64_t* hi, uint64_t* lo) {
    const uint64_t sign = d & (uint64_t{1} << 63);
    uint64_t exp = (d >> 52) & 0x7ffu, mant = d & ((uint64_t{1} << 52) - 1u);
    if (exp == 0x7ff) {
        exp = 0x7fff;
        if (mant) mant |= uint64_t{1} << 51; // quiet NaN
    } else if (exp) {
        exp += 16383 - 1023;
    } else if (mant) {
        const unsigned up = static_cast<unsigned>(__builtin_clzll(mant)) - 11u; // subnormal doubles are normal quads
        mant = (mant << up) & ((uint64_t{1} << 52) - 1u);
        exp = 16383 - 1023 + 1 - up;
    }
    *hi = sign | (exp << 48) | (mant >> 4);
    *lo = mant << 60;
}

} // namespace

#endif

#if __SIZEOF_LONG_DOUBLE__ == 16 && __LDBL_MANT_DIG__ == 113

namespace {

double quad_to_double(long double x) {
    uint64_t w[2];
    __builtin_memcpy(w, &x, sizeof(w));
#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
    const uint64_t bits = quad_bits_to_double_bits(w[0], w[1]);
#else
    const uint64_t bits = quad_bits_to_double_bits(w[1], w[0]);
#endif
    double d;
    __builtin_memcpy(&d, &bits, sizeof(d));
    return d;
}

long double double_to_quad(double d) {
    uint64_t bits, w[2];
    __builtin_memcpy(&bits, &d, sizeof(bits));
#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
    double_bits_to_quad_bits(bits, &w[0], &w[1]);
#else
    double_bits_to_quad_bits(bits, &w[1], &w[0]);
#endif
    long double x;
    __builtin_memcpy(&x, w, sizeof(x));
    return x;
}

void quad_unpack(long double x, uint64_t* hi, uint64_t* lo) {
    uint64_t w[2];
    __builtin_memcpy(w, &x, sizeof(w));
#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
    *hi = w[0];
    *lo = w[1];
#else
    *hi = w[1];
    *lo = w[0];
#endif
}

bool quad_isnan(uint64_t hi, uint64_t lo) {
    const uint64_t exp = (hi >> 48) & 0x7fffu;
    const uint64_t mant_hi = hi & ((uint64_t{1} << 48) - 1u);
    return exp == 0x7fffu && (mant_hi != 0 || lo != 0);
}

int quad_cmp(long double a, long double b, int unord_ret) {
    uint64_t ahi, alo, bhi, blo;
    quad_unpack(a, &ahi, &alo);
    quad_unpack(b, &bhi, &blo);
    if (quad_isnan(ahi, alo) || quad_isnan(bhi, blo)) return unord_ret;
    const uint64_t amag_hi = ahi & ~(uint64_t{1} << 63);
    const uint64_t bmag_hi = bhi & ~(uint64_t{1} << 63);
    if ((amag_hi | alo) == 0 && (bmag_hi | blo) == 0) return 0; // +0 == -0
    const bool aneg = (ahi >> 63) != 0;
    const bool bneg = (bhi >> 63) != 0;
    if (aneg != bneg) return aneg ? -1 : 1;
    int mag = 0;
    if (amag_hi != bmag_hi) mag = amag_hi < bmag_hi ? -1 : 1;
    else if (alo != blo)    mag = alo < blo ? -1 : 1;
    return aneg ? -mag : mag;
}

} // namespace

extern "C" {

double __trunctfdf2(long double x) { return quad_to_double(x); }
long double __extenddftf2(double x) { return double_to_quad(x); }
int __unordtf2(long double a, long double b) {
    uint64_t ahi, alo, bhi, blo;
    quad_unpack(a, &ahi, &alo);
    quad_unpack(b, &bhi, &blo);
    return (quad_isnan(ahi, alo) || quad_isnan(bhi, blo)) ? 1 : 0;
}
int __eqtf2(long double a, long double b) { return quad_cmp(a, b, 1); }
int __netf2(long double a, long double b) { return quad_cmp(a, b, 1); }
int __lttf2(long double a, long double b) { return quad_cmp(a, b, 1); }
int __letf2(long double a, long double b) { return quad_cmp(a, b, 1); }
int __gttf2(long double a, long double b) { return quad_cmp(a, b, -1); }
int __getf2(long double a, long double b) { return quad_cmp(a, b, -1); }

#if defined(__sparc__)
// The SPARC V9 ABI passes quad operands of its _Qp_* helpers by reference.
double _Qp_qtod(const long double* x) { return quad_to_double(*x); }
void _Qp_dtoq(long double* to, double x) { *to = double_to_quad(x); }
#endif

}

#endif

#if defined(__SIZEOF_INT128__) && !defined(__ia64__)
extern "C" {

namespace {
union TiWords {
    __int128 ti;
    unsigned __int128 uti;
    struct {
#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
        uint64_t hi;
        uint64_t lo;
#else
        uint64_t lo;
        uint64_t hi;
#endif
    } w;
};
} // namespace

__int128 __ashlti3(__int128 a, int b) {
    TiWords u;
    u.ti = a;
    const unsigned s = static_cast<unsigned>(b) & 127u;
    if (s == 0u) return a;
    if (s >= 64u) {
        u.w.hi = u.w.lo << (s - 64u);
        u.w.lo = 0;
    } else {
        u.w.hi = (u.w.hi << s) | (u.w.lo >> (64u - s));
        u.w.lo <<= s;
    }
    return u.ti;
}

__int128 __lshrti3(__int128 a, int b) {
    TiWords u;
    u.ti = a;
    const unsigned s = static_cast<unsigned>(b) & 127u;
    if (s == 0u) return a;
    if (s >= 64u) {
        u.w.lo = u.w.hi >> (s - 64u);
        u.w.hi = 0;
    } else {
        u.w.lo = (u.w.lo >> s) | (u.w.hi << (64u - s));
        u.w.hi >>= s;
    }
    return u.ti;
}

__int128 __ashrti3(__int128 a, int b) {
    TiWords u;
    u.ti = a;
    const unsigned s = static_cast<unsigned>(b) & 127u;
    if (s == 0u) return a;
    const int64_t sh = static_cast<int64_t>(u.w.hi);
    if (s >= 64u) {
        u.w.lo = static_cast<uint64_t>(sh >> (s - 64u));
        u.w.hi = static_cast<uint64_t>(sh >> 63);
    } else {
        u.w.lo = (u.w.lo >> s) | (u.w.hi << (64u - s));
        u.w.hi = static_cast<uint64_t>(sh >> s);
    }
    return u.ti;
}

} // extern "C"
#endif
