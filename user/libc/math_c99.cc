// C99 <math.h> completion: hyperbolic, exp/log variants, rounding, classification helpers, fma, gamma
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "libc/math.h"

#include <limits.h>
#include <stdint.h>

namespace {

constexpr double kLn2 = 0.69314718055994530941723212145818;

inline uint64_t bits_of(double d) {
    uint64_t u;
    __builtin_memcpy(&u, &d, sizeof(u));
    return u;
}

inline double from_bits(uint64_t u) {
    double d;
    __builtin_memcpy(&d, &u, sizeof(d));
    return d;
}

inline uint32_t bits_of(float f) {
    uint32_t u;
    __builtin_memcpy(&u, &f, sizeof(u));
    return u;
}

inline float from_bits32(uint32_t u) {
    float f;
    __builtin_memcpy(&f, &u, sizeof(f));
    return f;
}

// Exact IEEE remainder of |x| / |y| truncated toward zero (C fmod), shift-subtract on the mantissas.
double exact_fmod(double x, double y, uint32_t* quo_low) {
    uint64_t ux = bits_of(x), uy = bits_of(y);
    const uint64_t sx = ux & 0x8000000000000000ULL;
    int ex = static_cast<int>((ux >> 52) & 0x7FF), ey = static_cast<int>((uy >> 52) & 0x7FF);
    if (quo_low) *quo_low = 0;
    if ((uy << 1) == 0 || ex == 0x7FF || isnan(y)) return (x * y) / (x * y);
    if ((ux << 1) <= (uy << 1)) {
        if ((ux << 1) == (uy << 1)) {
            if (quo_low) *quo_low = 1;
            return 0.0 * x;
        }
        return x;
    }
    // Normalize mantissas (handle subnormals).
    if (ex == 0) {
        for (uint64_t i = ux << 12; (i >> 63) == 0; --ex, i <<= 1) {}
        ux <<= -ex + 1;
    } else {
        ux &= (~0ULL) >> 12;
        ux |= 1ULL << 52;
    }
    if (ey == 0) {
        for (uint64_t i = uy << 12; (i >> 63) == 0; --ey, i <<= 1) {}
        uy <<= -ey + 1;
    } else {
        uy &= (~0ULL) >> 12;
        uy |= 1ULL << 52;
    }
    uint32_t q = 0;
    for (; ex > ey; --ex) {
        const uint64_t i = ux - uy;
        q <<= 1;
        if ((i >> 63) == 0) {
            if (i == 0) {
                if (quo_low) *quo_low = q + 1;
                return 0.0 * x;
            }
            ux = i;
            ++q;
        }
        ux <<= 1;
    }
    const uint64_t i = ux - uy;
    q <<= 1;
    if ((i >> 63) == 0) {
        if (i == 0) {
            if (quo_low) *quo_low = q + 1;
            return 0.0 * x;
        }
        ux = i;
        ++q;
    }
    for (; (ux >> 52) == 0; ux <<= 1, --ex) {}
    if (ex > 0) {
        ux -= 1ULL << 52;
        ux |= static_cast<uint64_t>(ex) << 52;
    } else {
        ux >>= -ex + 1;
    }
    if (quo_low) *quo_low = q;
    return from_bits(ux | sx);
}

double round_to_even(double x) {
    if (!isfinite(x) || fabs(x) >= 4503599627370496.0) return x;
    double t = trunc(x);
    const double d = fabs(x - t);
    if (d > 0.5 || (d == 0.5 && fmod(t, 2.0) != 0.0)) t += copysign(1.0, x);
    return (t == 0.0) ? copysign(0.0, x) : t;
}

double lanczos_gamma_pos(double x) { // Gamma(x) for x >= 0.5
    static const double kG = 7.0;
    static const double kC[9] = {0.99999999999980993, 676.5203681218851, -1259.1392167224028,
                                 771.32342877765313, -176.61502916214059, 12.507343278686905,
                                 -0.13857109526572012, 9.9843695780195716e-6, 1.5056327351493116e-7};
    x -= 1.0;
    double a = kC[0];
    const double t = x + kG + 0.5;
    for (int i = 1; i < 9; ++i) a += kC[i] / (x + static_cast<double>(i));
    return 2.5066282746310005024 * pow(t, x + 0.5) * exp(-t) * a;
}

double lanczos_lgamma_pos(double x) { // log(Gamma(x)) for x >= 0.5
    static const double kG = 7.0;
    static const double kC[9] = {0.99999999999980993, 676.5203681218851, -1259.1392167224028,
                                 771.32342877765313, -176.61502916214059, 12.507343278686905,
                                 -0.13857109526572012, 9.9843695780195716e-6, 1.5056327351493116e-7};
    x -= 1.0;
    double a = kC[0];
    const double t = x + kG + 0.5;
    for (int i = 1; i < 9; ++i) a += kC[i] / (x + static_cast<double>(i));
    return 0.91893853320467274178 + (x + 0.5) * log(t) - t + log(a);
}

} // namespace

extern "C" {

// --- Exponential / logarithmic ---

double exp2(double x) {
    if (isnan(x)) return x;
    if (x >= 1024.0) return HUGE_VAL;
    if (x < -1075.0) return 0.0;
    const double n = round_to_even(x);
    const double f = x - n;
    if (f == 0.0) return ldexp(1.0, static_cast<int>(n));
    return ldexp(exp(f * kLn2), static_cast<int>(n));
}

double expm1(double x) {
    if (isnan(x) || x == 0.0) return x;
    if (fabs(x) < 0.5) {
        double term = x, sum = x;
        for (int n = 2; n < 30; ++n) {
            term *= x / static_cast<double>(n);
            const double prev = sum;
            sum += term;
            if (sum == prev) break;
        }
        return sum;
    }
    return exp(x) - 1.0;
}

double log1p(double x) {
    if (isnan(x)) return x;
    if (x == -1.0) return -HUGE_VAL;
    if (x < -1.0) return NAN;
    const double u = 1.0 + x;
    if (u == 1.0) return x;
    return log(u) - ((u - 1.0) - x) / u; // corrects the rounding error of 1 + x
}

int ilogb(double x) {
    const uint64_t u = bits_of(x);
    const int e = static_cast<int>((u >> 52) & 0x7FF);
    if (e == 0x7FF) return (u << 12) ? FP_ILOGBNAN : INT_MAX;
    if (e == 0) {
        uint64_t m = u << 12;
        if (m == 0) return FP_ILOGB0;
        int r = -1023;
        while ((m >> 63) == 0) { --r; m <<= 1; }
        return r;
    }
    return e - 1023;
}

double logb(double x) {
    if (isnan(x)) return x;
    if (isinf(x)) return HUGE_VAL;
    if (x == 0.0) return -HUGE_VAL;
    return static_cast<double>(ilogb(x));
}

double scalbn(double x, int n) { return ldexp(x, n); }
double scalbln(double x, long n) {
    if (n > INT_MAX) n = INT_MAX;
    if (n < INT_MIN) n = INT_MIN;
    return ldexp(x, static_cast<int>(n));
}

double cbrt(double x) {
    if (x == 0.0 || !isfinite(x)) return x;
    const double ax = fabs(x);
    double r = exp(log(ax) / 3.0);
    for (int i = 0; i < 3; ++i) r = r - (r * r * r - ax) / (3.0 * r * r);
    return copysign(r, x);
}

double hypot(double x, double y) {
    if (isinf(x) || isinf(y)) return HUGE_VAL;
    if (isnan(x) || isnan(y)) return NAN;
    x = fabs(x);
    y = fabs(y);
    if (x < y) { const double t = x; x = y; y = t; }
    if (x == 0.0) return 0.0;
    const double r = y / x;
    return x * sqrt(1.0 + r * r);
}

// --- Hyperbolic ---

double sinh(double x) {
    if (isnan(x) || x == 0.0) return x;
    const double ax = fabs(x);
    if (ax < 22.0) {
        const double t = expm1(ax);
        return copysign((t + t / (t + 1.0)) * 0.5, x);
    }
    if (ax < 709.0) return copysign(0.5 * exp(ax), x);
    const double h = exp(0.5 * ax);
    return copysign(0.5 * h * h, x);
}

double cosh(double x) {
    if (isnan(x)) return x;
    const double ax = fabs(x);
    if (ax < 22.0) {
        const double e = exp(ax);
        return 0.5 * (e + 1.0 / e);
    }
    if (ax < 709.0) return 0.5 * exp(ax);
    const double h = exp(0.5 * ax);
    return 0.5 * h * h;
}

double tanh(double x) {
    if (isnan(x) || x == 0.0) return x;
    const double ax = fabs(x);
    if (ax > 22.0) return copysign(1.0, x);
    const double t = expm1(-2.0 * ax);
    return copysign(-t / (t + 2.0), x);
}

double asinh(double x) {
    if (!isfinite(x) || x == 0.0) return x;
    const double ax = fabs(x);
    double r;
    if (ax > 1e150) r = log(ax) + kLn2;
    else r = log1p(ax + ax * ax / (1.0 + sqrt(1.0 + ax * ax)));
    return copysign(r, x);
}

double acosh(double x) {
    if (isnan(x)) return x;
    if (x < 1.0) return NAN;
    if (x > 1e150) return log(x) + kLn2;
    const double t = x - 1.0;
    return log1p(t + sqrt(2.0 * t + t * t));
}

double atanh(double x) {
    if (isnan(x)) return x;
    const double ax = fabs(x);
    if (ax > 1.0) return NAN;
    if (ax == 1.0) return copysign(HUGE_VAL, x);
    return copysign(0.5 * log1p(2.0 * ax / (1.0 - ax)), x);
}

// --- Rounding / remainders ---

double rint(double x) { return round_to_even(x); }
double nearbyint(double x) { return round_to_even(x); }
long lrint(double x) { return static_cast<long>(round_to_even(x)); }
long long llrint(double x) { return static_cast<long long>(round_to_even(x)); }
long lround(double x) { return static_cast<long>(round(x)); }
long long llround(double x) { return static_cast<long long>(round(x)); }

double remquo(double x, double y, int* quo) {
    if (isnan(x) || isnan(y) || isinf(x) || y == 0.0) {
        if (quo) *quo = 0;
        return (x * y) / (x * y);
    }
    const bool qneg = signbit(x) != signbit(y);
    const double ay = fabs(y);
    uint32_t q = 0;
    double r = exact_fmod(fabs(x), ay, &q);
    // Round the quotient to nearest even (ay * 0.5 is exact except for the smallest subnormal).
    if (r > ay * 0.5 || (r == ay * 0.5 && (q & 1u))) {
        r -= ay;
        ++q;
    }
    if (quo) {
        const int qv = static_cast<int>(q & 0x7FFFFFFFu);
        *quo = qneg ? -qv : qv;
    }
    return signbit(x) ? -r : r;
}

double remainder(double x, double y) {
    int q;
    return remquo(x, y, &q);
}

double fdim(double x, double y) {
    if (isnan(x) || isnan(y)) return NAN;
    return (x > y) ? x - y : 0.0;
}

double fmax(double x, double y) {
    if (isnan(x)) return y;
    if (isnan(y)) return x;
    if (x == y) return signbit(x) ? y : x;
    return (x > y) ? x : y;
}

double fmin(double x, double y) {
    if (isnan(x)) return y;
    if (isnan(y)) return x;
    if (x == y) return signbit(x) ? x : y;
    return (x < y) ? x : y;
}

double nextafter(double x, double y) {
    if (isnan(x) || isnan(y)) return x + y;
    if (x == y) return y;
    if (x == 0.0) return copysign(from_bits(1), y);
    uint64_t u = bits_of(x);
    if ((y > x) == (x > 0.0)) ++u;
    else --u;
    return from_bits(u);
}

double nexttoward(double x, long double y) { return nextafter(x, static_cast<double>(y)); }

double nan(const char* /*tag*/) { return __builtin_nan(""); }

// fma(x, y, z) via an exact two-product (Veltkamp/Dekker split) and compensated summation.
double fma(double x, double y, double z) {
    if (!isfinite(x) || !isfinite(y) || !isfinite(z)) return x * y + z;
    if (x == 0.0 || y == 0.0) return x * y + z;
    // Scale operands away from overflow/underflow of the split.
    int ex = 0, ey = 0;
    const double mx = frexp(x, &ex), my = frexp(y, &ey);
    const double p = mx * my;
    constexpr double kSplit = 134217729.0; // 2^27 + 1
    const double cx = kSplit * mx, cy = kSplit * my;
    const double xh = cx - (cx - mx), xl = mx - xh;
    const double yh = cy - (cy - my), yl = my - yh;
    const double perr = ((xh * yh - p) + xh * yl + xl * yh) + xl * yl; // p + perr == mx * my exactly
    const int e = ex + ey;
    if (e > 900 || e < -900 || fabs(z) > 1e300 || (z != 0.0 && fabs(z) < 1e-300)) {
        return ldexp(p, e) + z + ldexp(perr, e);
    }
    const double ph = ldexp(p, e), pl = ldexp(perr, e);
    const double s = ph + z;
    const double bp = s - ph;
    const double serr = (ph - (s - bp)) + (z - bp); // s + serr == ph + z exactly
    return s + (serr + pl);
}

// --- Error and gamma functions ---

double erf(double x) {
    if (isnan(x)) return x;
    const double ax = fabs(x);
    if (ax > 6.0) return copysign(1.0, x);
    if (ax < 2.5) {
        // Maclaurin series: erf(x) = 2/sqrt(pi) * sum (-1)^n x^(2n+1) / (n! (2n+1))
        const double x2 = ax * ax;
        double term = ax, sum = ax;
        for (int n = 1; n < 80; ++n) {
            term *= -x2 / static_cast<double>(n);
            const double add = term / static_cast<double>(2 * n + 1);
            sum += add;
            if (fabs(add) < 1e-17 * fabs(sum)) break;
        }
        return copysign(sum * 1.1283791670955125739, x);
    }
    return copysign(1.0 - erfc(ax), x);
}

double erfc(double x) {
    if (isnan(x)) return x;
    if (x < 2.5) return 1.0 - erf(x);
    if (x > 27.3) return 0.0;
    // Continued fraction (Lentz): erfc(x) = exp(-x^2)/sqrt(pi) * 1/(x + 1/2/(x + 1/(x + 3/2/(x + ...))))
    double f = x, c = x, d = 0.0;
    for (int n = 1; n < 200; ++n) {
        const double an = static_cast<double>(n) * 0.5;
        d = x + an * d;
        d = (d == 0.0) ? 1e-300 : 1.0 / d;
        c = x + an / c;
        if (c == 0.0) c = 1e-300;
        const double delta = c * d;
        f *= delta;
        if (fabs(delta - 1.0) < 1e-16) break;
    }
    return exp(-x * x) / (f * 1.7724538509055160273);
}

double tgamma(double x) {
    if (isnan(x)) return x;
    if (x == 0.0) return copysign(HUGE_VAL, x);
    if (isinf(x)) return (x > 0.0) ? x : NAN;
    if (x < 0.0 && trunc(x) == x) return NAN;
    if (x > 171.7) return HUGE_VAL;
    if (x < 0.5) return M_PI / (sin(M_PI * x) * lanczos_gamma_pos(1.0 - x));
    return lanczos_gamma_pos(x);
}

double lgamma(double x) {
    if (isnan(x)) return x;
    if (isinf(x)) return HUGE_VAL;
    if (x <= 0.0 && trunc(x) == x) return HUGE_VAL;
    if (x < 0.5) return log(M_PI / fabs(sin(M_PI * x))) - lanczos_lgamma_pos(1.0 - x);
    return lanczos_lgamma_pos(x);
}

// --- float variants ---

#define KRNL_F1(name) float name##f(float x) { return static_cast<float>(name(static_cast<double>(x))); }
#define KRNL_F2(name) \
    float name##f(float x, float y) { return static_cast<float>(name(static_cast<double>(x), static_cast<double>(y))); }

KRNL_F1(exp2)
KRNL_F1(expm1)
KRNL_F1(log1p)
KRNL_F1(logb)
KRNL_F1(cbrt)
KRNL_F1(sinh)
KRNL_F1(cosh)
KRNL_F1(tanh)
KRNL_F1(asinh)
KRNL_F1(acosh)
KRNL_F1(atanh)
KRNL_F1(rint)
KRNL_F1(nearbyint)
KRNL_F1(erf)
KRNL_F1(erfc)
KRNL_F1(tgamma)
KRNL_F1(lgamma)
KRNL_F2(hypot)
KRNL_F2(remainder)
KRNL_F2(fdim)

#undef KRNL_F1
#undef KRNL_F2

float copysignf(float x, float y) {
    return from_bits32((bits_of(x) & 0x7FFFFFFFu) | (bits_of(y) & 0x80000000u));
}
float fmaxf(float x, float y) { return static_cast<float>(fmax(x, y)); }
float fminf(float x, float y) { return static_cast<float>(fmin(x, y)); }
float fmaf(float x, float y, float z) {
    return static_cast<float>(static_cast<double>(x) * static_cast<double>(y) + static_cast<double>(z));
}
float ldexpf(float x, int e) { return static_cast<float>(ldexp(static_cast<double>(x), e)); }
float scalbnf(float x, int n) { return ldexpf(x, n); }
float scalblnf(float x, long n) { return static_cast<float>(scalbln(static_cast<double>(x), n)); }
float frexpf(float x, int* e) { return static_cast<float>(frexp(static_cast<double>(x), e)); }
int ilogbf(float x) { return ilogb(static_cast<double>(x)); }
long lrintf(float x) { return lrint(static_cast<double>(x)); }
long long llrintf(float x) { return llrint(static_cast<double>(x)); }
long lroundf(float x) { return lround(static_cast<double>(x)); }
long long llroundf(float x) { return llround(static_cast<double>(x)); }
float remquof(float x, float y, int* quo) {
    return static_cast<float>(remquo(static_cast<double>(x), static_cast<double>(y), quo));
}
float nanf(const char* /*tag*/) { return __builtin_nanf(""); }
float nextafterf(float x, float y) {
    if (isnan(x) || isnan(y)) return x + y;
    if (x == y) return y;
    if (x == 0.0f) return copysignf(from_bits32(1u), y);
    uint32_t u = bits_of(x);
    if ((y > x) == (x > 0.0f)) ++u;
    else --u;
    return from_bits32(u);
}
float nexttowardf(float x, long double y) {
    const double dy = static_cast<double>(y);
    if (isnan(x) || isnan(dy)) return static_cast<float>(x + dy);
    if (static_cast<double>(x) == dy) return static_cast<float>(dy);
    return nextafterf(x, (dy > static_cast<double>(x)) ? HUGE_VALF : -HUGE_VALF);
}

// --- long double variants (computed in double precision) ---

#define KRNL_L1(name) long double name##l(long double x) { return static_cast<long double>(name(static_cast<double>(x))); }
#define KRNL_L2(name)                                                                              \
    long double name##l(long double x, long double y) {                                            \
        return static_cast<long double>(name(static_cast<double>(x), static_cast<double>(y)));    \
    }

KRNL_L1(sin) KRNL_L1(cos) KRNL_L1(tan) KRNL_L1(asin) KRNL_L1(acos) KRNL_L1(atan)
KRNL_L1(sinh) KRNL_L1(cosh) KRNL_L1(tanh) KRNL_L1(asinh) KRNL_L1(acosh) KRNL_L1(atanh)
KRNL_L1(exp) KRNL_L1(exp2) KRNL_L1(expm1) KRNL_L1(log) KRNL_L1(log2) KRNL_L1(log10)
KRNL_L1(log1p) KRNL_L1(logb) KRNL_L1(sqrt) KRNL_L1(cbrt) KRNL_L1(fabs) KRNL_L1(floor)
KRNL_L1(ceil) KRNL_L1(round) KRNL_L1(trunc) KRNL_L1(rint) KRNL_L1(nearbyint)
KRNL_L1(erf) KRNL_L1(erfc) KRNL_L1(tgamma) KRNL_L1(lgamma)
KRNL_L2(atan2) KRNL_L2(hypot) KRNL_L2(pow) KRNL_L2(fmod) KRNL_L2(remainder) KRNL_L2(copysign)
KRNL_L2(nextafter) KRNL_L2(fdim) KRNL_L2(fmax) KRNL_L2(fmin)

#undef KRNL_L1
#undef KRNL_L2

long double fmal(long double x, long double y, long double z) {
    return static_cast<long double>(fma(static_cast<double>(x), static_cast<double>(y), static_cast<double>(z)));
}
long double ldexpl(long double x, int e) { return static_cast<long double>(ldexp(static_cast<double>(x), e)); }
long double scalbnl(long double x, int n) { return ldexpl(x, n); }
long double scalblnl(long double x, long n) { return static_cast<long double>(scalbln(static_cast<double>(x), n)); }
long double frexpl(long double x, int* e) { return static_cast<long double>(frexp(static_cast<double>(x), e)); }
long double modfl(long double x, long double* iptr) {
    double ip = 0.0;
    const double r = modf(static_cast<double>(x), &ip);
    if (iptr) *iptr = static_cast<long double>(ip);
    return static_cast<long double>(r);
}
int ilogbl(long double x) { return ilogb(static_cast<double>(x)); }
long lrintl(long double x) { return lrint(static_cast<double>(x)); }
long long llrintl(long double x) { return llrint(static_cast<double>(x)); }
long lroundl(long double x) { return lround(static_cast<double>(x)); }
long long llroundl(long double x) { return llround(static_cast<double>(x)); }
long double remquol(long double x, long double y, int* quo) {
    return static_cast<long double>(remquo(static_cast<double>(x), static_cast<double>(y), quo));
}
long double nanl(const char* /*tag*/) { return __builtin_nanl(""); }

} // extern "C"

// Exact fmod used by math.cc's fmod().
double __krnl_exact_fmod(double x, double y) { return exact_fmod(x, y, nullptr); }
