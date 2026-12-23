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

long double quad_pack(uint64_t hi, uint64_t lo) {
    uint64_t w[2];
#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
    w[0] = hi;
    w[1] = lo;
#else
    w[0] = lo;
    w[1] = hi;
#endif
    long double x;
    __builtin_memcpy(&x, w, sizeof(x));
    return x;
}

uint64_t quad_to_u64(uint64_t hi, uint64_t lo) {
    if (hi >> 63) return 0;
    const int32_t exp = static_cast<int32_t>((hi >> 48) & 0x7fffu);
    if (exp < 16383) return 0;
    const unsigned shift = static_cast<unsigned>(exp - 16383);
    if (shift >= 64u) return ~uint64_t{0};
    const uint64_t sig_hi = (hi & ((uint64_t{1} << 48) - 1u)) | (uint64_t{1} << 48);
    if (shift <= 48u) return sig_hi >> (48u - shift);
    return (sig_hi << (shift - 48u)) | (lo >> (112u - shift));
}

long double u64_to_quad(uint64_t u, bool neg) {
    if (u == 0) return quad_pack(neg ? (uint64_t{1} << 63) : 0u, 0u);
    const unsigned lz = static_cast<unsigned>(__builtin_clzll(u));
    const uint64_t exp = 16383u + (63u - lz);
    const uint64_t frac = (u << lz) << 1;
    const uint64_t sign = neg ? (uint64_t{1} << 63) : 0u;
    return quad_pack(sign | (exp << 48) | (frac >> 16), frac << 48);
}

} // namespace

extern "C" {

double __trunctfdf2(long double x) { return quad_to_double(x); }
float __trunctfsf2(long double x) { return static_cast<float>(quad_to_double(x)); }
long double __extenddftf2(double x) { return double_to_quad(x); }
long double __extendsftf2(float x) { return double_to_quad(static_cast<double>(x)); }
long double __floatunditf(uint64_t u) { return u64_to_quad(u, false); }
long double __floatditf(int64_t s) {
    if (s >= 0) return u64_to_quad(static_cast<uint64_t>(s), false);
    return u64_to_quad(uint64_t{0} - static_cast<uint64_t>(s), true);
}
long double __floatunsitf(uint32_t u) { return u64_to_quad(u, false); }
long double __floatsitf(int32_t s) { return __floatditf(s); }
uint64_t __fixunstfdi(long double x) {
    uint64_t hi, lo;
    quad_unpack(x, &hi, &lo);
    return quad_to_u64(hi, lo);
}
int64_t __fixtfdi(long double x) {
    uint64_t hi, lo;
    quad_unpack(x, &hi, &lo);
    const bool neg = (hi >> 63) != 0;
    const uint64_t mag = quad_to_u64(hi & ~(uint64_t{1} << 63), lo);
    if (!neg) return mag >= (uint64_t{1} << 63) ? INT64_MAX : static_cast<int64_t>(mag);
    if (mag >= (uint64_t{1} << 63)) return INT64_MIN;
    return -static_cast<int64_t>(mag);
}
uint32_t __fixunstfsi(long double x) { return static_cast<uint32_t>(__fixunstfdi(x)); }
int32_t __fixtfsi(long double x) { return static_cast<int32_t>(__fixtfdi(x)); }
long double __addtf3(long double a, long double b) { return double_to_quad(quad_to_double(a) + quad_to_double(b)); }
long double __subtf3(long double a, long double b) { return double_to_quad(quad_to_double(a) - quad_to_double(b)); }
long double __multf3(long double a, long double b) { return double_to_quad(quad_to_double(a) * quad_to_double(b)); }
long double __divtf3(long double a, long double b) { return double_to_quad(quad_to_double(a) / quad_to_double(b)); }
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

#if defined(__sparc__) && defined(__arch64__)
// The SPARC V9 ABI passes quad operands of its _Qp_* helpers by reference.
double _Qp_qtod(const long double* x) { return quad_to_double(*x); }
void _Qp_dtoq(long double* to, double x) { *to = double_to_quad(x); }
float _Qp_qtos(const long double* x) { return __trunctfsf2(*x); }
void _Qp_stoq(long double* to, float x) { *to = __extendsftf2(x); }
int32_t _Qp_qtoi(const long double* x) { return __fixtfsi(*x); }
uint32_t _Qp_qtoui(const long double* x) { return __fixunstfsi(*x); }
int64_t _Qp_qtox(const long double* x) { return __fixtfdi(*x); }
uint64_t _Qp_qtoux(const long double* x) { return __fixunstfdi(*x); }
void _Qp_itoq(long double* to, int32_t x) { *to = __floatsitf(x); }
void _Qp_uitoq(long double* to, uint32_t x) { *to = __floatunsitf(x); }
void _Qp_xtoq(long double* to, int64_t x) { *to = __floatditf(x); }
void _Qp_uxtoq(long double* to, uint64_t x) { *to = __floatunditf(x); }
void _Qp_add(long double* to, const long double* a, const long double* b) { *to = __addtf3(*a, *b); }
void _Qp_sub(long double* to, const long double* a, const long double* b) { *to = __subtf3(*a, *b); }
void _Qp_mul(long double* to, const long double* a, const long double* b) { *to = __multf3(*a, *b); }
void _Qp_div(long double* to, const long double* a, const long double* b) { *to = __divtf3(*a, *b); }
// 0 equal, 1 less, 2 greater, 3 unordered: the values of an fcc field
int _Qp_cmp(const long double* a, const long double* b) {
    const int r = quad_cmp(*a, *b, 3);
    return r == 3 ? 3 : r < 0 ? 1 : r > 0 ? 2 : 0;
}
int _Qp_cmpe(const long double* a, const long double* b) { return _Qp_cmp(a, b); }
int _Qp_feq(const long double* a, const long double* b) { return _Qp_cmp(a, b) == 0; }
int _Qp_fne(const long double* a, const long double* b) { return _Qp_cmp(a, b) != 0; }
int _Qp_flt(const long double* a, const long double* b) { return _Qp_cmp(a, b) == 1; }
int _Qp_fle(const long double* a, const long double* b) { const int r = _Qp_cmp(a, b); return r == 0 || r == 1; }
int _Qp_fgt(const long double* a, const long double* b) { return _Qp_cmp(a, b) == 2; }
int _Qp_fge(const long double* a, const long double* b) { const int r = _Qp_cmp(a, b); return r == 0 || r == 2; }
#elif defined(__sparc__)
// The SPARC V8 _Q_* helpers take and return long double as C functions do
long double _Q_add(long double a, long double b) { return __addtf3(a, b); }
long double _Q_sub(long double a, long double b) { return __subtf3(a, b); }
long double _Q_mul(long double a, long double b) { return __multf3(a, b); }
long double _Q_div(long double a, long double b) { return __divtf3(a, b); }
double _Q_qtod(long double x) { return quad_to_double(x); }
long double _Q_dtoq(double x) { return double_to_quad(x); }
float _Q_qtos(long double x) { return __trunctfsf2(x); }
long double _Q_stoq(float x) { return __extendsftf2(x); }
int32_t _Q_qtoi(long double x) { return __fixtfsi(x); }
uint32_t _Q_qtou(long double x) { return __fixunstfsi(x); }
int64_t _Q_qtoll(long double x) { return __fixtfdi(x); }
uint64_t _Q_qtoull(long double x) { return __fixunstfdi(x); }
long double _Q_itoq(int32_t x) { return __floatsitf(x); }
long double _Q_utoq(uint32_t x) { return __floatunsitf(x); }
long double _Q_lltoq(int64_t x) { return __floatditf(x); }
long double _Q_ulltoq(uint64_t x) { return __floatunditf(x); }
// 0 equal, 1 less, 2 greater, 3 unordered: the values of an fcc field
int _Q_cmp(long double a, long double b) {
    const int r = quad_cmp(a, b, 3);
    return r == 3 ? 3 : r < 0 ? 1 : r > 0 ? 2 : 0;
}
int _Q_cmpe(long double a, long double b) { return _Q_cmp(a, b); }
int _Q_feq(long double a, long double b) { return _Q_cmp(a, b) == 0; }
int _Q_fne(long double a, long double b) { return _Q_cmp(a, b) != 0; }
int _Q_flt(long double a, long double b) { return _Q_cmp(a, b) == 1; }
int _Q_fle(long double a, long double b) { const int r = _Q_cmp(a, b); return r == 0 || r == 1; }
int _Q_fgt(long double a, long double b) { return _Q_cmp(a, b) == 2; }
int _Q_fge(long double a, long double b) { const int r = _Q_cmp(a, b); return r == 0 || r == 2; }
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
