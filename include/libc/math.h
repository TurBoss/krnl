// Standard C99 <math.h> floating-point math library declarations
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#ifdef __cplusplus
extern "C" {
#endif

#define M_E        2.71828182845904523536
#define M_LOG2E    1.44269504088896340736
#define M_LOG10E   0.434294481903251827651
#define M_LN2      0.693147180559945309417
#define M_LN10     2.30258509299404568402
#define M_PI       3.14159265358979323846
#define M_PI_2     1.57079632679489661923
#define M_PI_4     0.785398163397448309616
#define M_1_PI     0.318309886183790671538
#define M_2_PI     0.636619772367581343076
#define M_2_SQRTPI 1.12837916709551257390
#define M_SQRT2    1.41421356237309504880
#define M_SQRT1_2  0.707106781186547524401

#define HUGE_VAL  (__builtin_huge_val())
#define HUGE_VALF (__builtin_huge_valf())
#define HUGE_VALL (__builtin_huge_vall())
#define INFINITY  (__builtin_inff())
#define NAN       (__builtin_nanf(""))

#define FP_NAN       0
#define FP_INFINITE  1
#define FP_ZERO      2
#define FP_SUBNORMAL 3
#define FP_NORMAL    4
#define FP_ILOGB0    (-2147483647 - 1)
#define FP_ILOGBNAN  (-2147483647 - 1)
#define MATH_ERRNO       1
#define MATH_ERREXCEPT   2
#define math_errhandling 0

typedef float  float_t;
typedef double double_t;

#define fpclassify(x)  __builtin_fpclassify(FP_NAN, FP_INFINITE, FP_NORMAL, FP_SUBNORMAL, FP_ZERO, x)
#define isnan(x)       __builtin_isnan(x)
#define isinf(x)       __builtin_isinf(x)
#define isfinite(x)    __builtin_isfinite(x)
#define isnormal(x)    __builtin_isnormal(x)
#define signbit(x)     __builtin_signbit(x)
#define isgreater(x, y)      __builtin_isgreater(x, y)
#define isgreaterequal(x, y) __builtin_isgreaterequal(x, y)
#define isless(x, y)         __builtin_isless(x, y)
#define islessequal(x, y)    __builtin_islessequal(x, y)
#define islessgreater(x, y)  __builtin_islessgreater(x, y)
#define isunordered(x, y)    __builtin_isunordered(x, y)

#define __KRNL_MATH_DECL(name) \
    double name(double x);     \
    float name##f(float x);    \
    long double name##l(long double x);
#define __KRNL_MATH_DECL2(name)        \
    double name(double x, double y);   \
    float name##f(float x, float y);   \
    long double name##l(long double x, long double y);

__KRNL_MATH_DECL(sin)
__KRNL_MATH_DECL(cos)
__KRNL_MATH_DECL(tan)
__KRNL_MATH_DECL(asin)
__KRNL_MATH_DECL(acos)
__KRNL_MATH_DECL(atan)
__KRNL_MATH_DECL2(atan2)
__KRNL_MATH_DECL(sinh)
__KRNL_MATH_DECL(cosh)
__KRNL_MATH_DECL(tanh)
__KRNL_MATH_DECL(asinh)
__KRNL_MATH_DECL(acosh)
__KRNL_MATH_DECL(atanh)
__KRNL_MATH_DECL(exp)
__KRNL_MATH_DECL(exp2)
__KRNL_MATH_DECL(expm1)
__KRNL_MATH_DECL(log)
__KRNL_MATH_DECL(log2)
__KRNL_MATH_DECL(log10)
__KRNL_MATH_DECL(log1p)
__KRNL_MATH_DECL(logb)
__KRNL_MATH_DECL(sqrt)
__KRNL_MATH_DECL(cbrt)
__KRNL_MATH_DECL2(hypot)
__KRNL_MATH_DECL2(pow)
__KRNL_MATH_DECL(fabs)
__KRNL_MATH_DECL(floor)
__KRNL_MATH_DECL(ceil)
__KRNL_MATH_DECL(round)
__KRNL_MATH_DECL(trunc)
__KRNL_MATH_DECL(rint)
__KRNL_MATH_DECL(nearbyint)
__KRNL_MATH_DECL2(fmod)
__KRNL_MATH_DECL2(remainder)
__KRNL_MATH_DECL2(copysign)
__KRNL_MATH_DECL2(nextafter)
__KRNL_MATH_DECL2(fdim)
__KRNL_MATH_DECL2(fmax)
__KRNL_MATH_DECL2(fmin)
__KRNL_MATH_DECL(erf)
__KRNL_MATH_DECL(erfc)
__KRNL_MATH_DECL(tgamma)
__KRNL_MATH_DECL(lgamma)

#undef __KRNL_MATH_DECL
#undef __KRNL_MATH_DECL2

double      fma(double x, double y, double z);
float       fmaf(float x, float y, float z);
long double fmal(long double x, long double y, long double z);
double      ldexp(double x, int exp);
float       ldexpf(float x, int exp);
long double ldexpl(long double x, int exp);
double      frexp(double x, int* exp);
float       frexpf(float x, int* exp);
long double frexpl(long double x, int* exp);
double      modf(double x, double* iptr);
float       modff(float x, float* iptr);
long double modfl(long double x, long double* iptr);
double      scalbn(double x, int n);
float       scalbnf(float x, int n);
long double scalbnl(long double x, int n);
double      scalbln(double x, long n);
float       scalblnf(float x, long n);
long double scalblnl(long double x, long n);
int         ilogb(double x);
int         ilogbf(float x);
int         ilogbl(long double x);
long        lrint(double x);
long        lrintf(float x);
long        lrintl(long double x);
long long   llrint(double x);
long long   llrintf(float x);
long long   llrintl(long double x);
long        lround(double x);
long        lroundf(float x);
long        lroundl(long double x);
long long   llround(double x);
long long   llroundf(float x);
long long   llroundl(long double x);
double      remquo(double x, double y, int* quo);
float       remquof(float x, float y, int* quo);
long double remquol(long double x, long double y, int* quo);
double      nan(const char* tag);
float       nanf(const char* tag);
long double nanl(const char* tag);
double      nexttoward(double x, long double y);
float       nexttowardf(float x, long double y);

#ifdef __cplusplus
}
#endif
