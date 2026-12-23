// SPDX-License-Identifier: GPL-2.0-only
/*
 * IEEE results through the FP trap handler, against exact expected values from
 * gen-fpt.py: denormals, overflow, infinities and NaNs in all rounding modes.
 * Copyright (C) 2026 René Rebe <rene@exactco.de>
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "fpt-vec.h"

static int fails, tests;

static unsigned long get_fsr(void)
{
	unsigned long v;

	__asm__ __volatile__ ("ld.c %%fsr,%0" : "=r"(v));
	return v;
}

static void set_fsr(unsigned long v)
{
	__asm__ __volatile__ ("st.c %0,%%fsr" : : "r"(v));
}

static __attribute__((noinline)) double dop(int k, double a, double b)
{
	return k == 0 ? a + b : k == 1 ? a - b : a * b;
}

static __attribute__((noinline)) float sop(int k, float a, float b)
{
	return k == 0 ? a + b : k == 1 ? a - b : a * b;
}

/* The pipelined forms: to the last stage with f0 pushed after it, popped from there. */
static __attribute__((noinline)) double dpipe(int k, double a, double b)
{
	double r;

	if (k == 2)
		__asm__ __volatile__ ("pfmul.dd %1,%2,%%f0\n\tpfmul.dd %%f0,%%f0,%%f0\n\t"
				      "pfmul.dd %%f0,%%f0,%0" : "=&f"(r) : "f"(a), "f"(b));
	else if (k == 1)
		__asm__ __volatile__ ("pfsub.dd %1,%2,%%f0\n\tpfadd.dd %%f0,%%f0,%%f0\n\t"
				      "pfadd.dd %%f0,%%f0,%%f0\n\tpfadd.dd %%f0,%%f0,%0"
				      : "=&f"(r) : "f"(a), "f"(b));
	else
		__asm__ __volatile__ ("pfadd.dd %1,%2,%%f0\n\tpfadd.dd %%f0,%%f0,%%f0\n\t"
				      "pfadd.dd %%f0,%%f0,%%f0\n\tpfadd.dd %%f0,%%f0,%0"
				      : "=&f"(r) : "f"(a), "f"(b));
	return r;
}

static __attribute__((noinline)) float spipe(int k, float a, float b)
{
	float r;

	if (k == 2)
		__asm__ __volatile__ ("pfmul.ss %1,%2,%%f0\n\tpfmul.ss %%f0,%%f0,%%f0\n\t"
				      "pfmul.ss %%f0,%%f0,%%f0\n\tpfmul.ss %%f0,%%f0,%0"
				      : "=&f"(r) : "f"(a), "f"(b));
	else if (k == 1)
		__asm__ __volatile__ ("pfsub.ss %1,%2,%%f0\n\tpfadd.ss %%f0,%%f0,%%f0\n\t"
				      "pfadd.ss %%f0,%%f0,%%f0\n\tpfadd.ss %%f0,%%f0,%0"
				      : "=&f"(r) : "f"(a), "f"(b));
	else
		__asm__ __volatile__ ("pfadd.ss %1,%2,%%f0\n\tpfadd.ss %%f0,%%f0,%%f0\n\t"
				      "pfadd.ss %%f0,%%f0,%%f0\n\tpfadd.ss %%f0,%%f0,%0"
				      : "=&f"(r) : "f"(a), "f"(b));
	return r;
}

static uint64_t bits_d(double v)
{
	uint64_t r;

	memcpy(&r, &v, 8);
	return r;
}

static uint32_t bits_s(float v)
{
	uint32_t r;

	memcpy(&r, &v, 4);
	return r;
}

static double from_d(uint64_t r)
{
	double v;

	memcpy(&v, &r, 8);
	return v;
}

static float from_s(uint32_t r)
{
	float v;

	memcpy(&v, &r, 4);
	return v;
}

static void report(const char *name, int k, int rm, unsigned long long a, unsigned long long b,
		   unsigned long long r, unsigned long long want)
{
	if (fails++ < 25)
		printf("FAIL %s op %d rm %d: %llx, %llx = %llx, want %llx\n", name, k, rm, a, b, r, want);
}

#define IS_NAN_D(x) (((x) & 0x7ff0000000000000ULL) == 0x7ff0000000000000ULL && ((x) << 12))
#define IS_NAN_S(x) (((x) & 0x7f800000U) == 0x7f800000U && ((x) << 9))

int main(void)
{
	unsigned long base = get_fsr() & ~0xcUL;
	unsigned i;

	printf("fsr at start %08lx\n", get_fsr());

	for (i = 0; i < sizeof vec_d / sizeof *vec_d; i++) {
		uint64_t r;

		set_fsr(base | vec_d[i].rm << 2);
		r = bits_d(dop(vec_d[i].k, from_d(vec_d[i].a), from_d(vec_d[i].b)));
		tests++;
		if (IS_NAN_D(vec_d[i].r) ? !IS_NAN_D(r) : r != vec_d[i].r)
			report("double", vec_d[i].k, vec_d[i].rm, vec_d[i].a, vec_d[i].b, r, vec_d[i].r);
		r = bits_d(dpipe(vec_d[i].k, from_d(vec_d[i].a), from_d(vec_d[i].b)));
		tests++;
		if (IS_NAN_D(vec_d[i].r) ? !IS_NAN_D(r) : r != vec_d[i].r)
			report("pipelined double", vec_d[i].k, vec_d[i].rm, vec_d[i].a, vec_d[i].b, r, vec_d[i].r);
	}
	printf("double: %d tests, %d failures\n", tests, fails);

	for (i = 0; i < sizeof vec_s / sizeof *vec_s; i++) {
		uint32_t r;

		set_fsr(base | vec_s[i].rm << 2);
		r = bits_s(sop(vec_s[i].k, from_s(vec_s[i].a), from_s(vec_s[i].b)));
		tests++;
		if (IS_NAN_S(vec_s[i].r) ? !IS_NAN_S(r) : r != vec_s[i].r)
			report("single", vec_s[i].k, vec_s[i].rm, vec_s[i].a, vec_s[i].b, r, vec_s[i].r);
		r = bits_s(spipe(vec_s[i].k, from_s(vec_s[i].a), from_s(vec_s[i].b)));
		tests++;
		if (IS_NAN_S(vec_s[i].r) ? !IS_NAN_S(r) : r != vec_s[i].r)
			report("pipelined single", vec_s[i].k, vec_s[i].rm, vec_s[i].a, vec_s[i].b, r, vec_s[i].r);
	}
	printf("+single: %d tests, %d failures\n", tests, fails);

	for (i = 0; i < sizeof vec_ds / sizeof *vec_ds; i++) {
		volatile double a = from_d(vec_ds[i].a);
		uint32_t r;

		set_fsr(base | vec_ds[i].rm << 2);
		r = bits_s((float)a);
		tests++;
		if (r != vec_ds[i].r)
			report("d-to-s", 0, vec_ds[i].rm, vec_ds[i].a, 0, r, vec_ds[i].r);
	}
	set_fsr(base);
	printf("+conversion: %d tests, %d failures\n", tests, fails);

	/* comparisons, also of denormals and NaN */
	{
		volatile double dn = from_d(1), dn2 = from_d(2), n = from_d(0x7ff8000000000000ULL), z = 0;
		int ok = dn2 > dn && dn < dn2 && dn != dn2 && dn > z && !(dn == z) && dn == dn &&
			 !(n == n) && !(n > z) && !(n < z) && n != n;

		printf("compares: %s\n", ok ? "ok" : "FAIL");
		tests++;
		fails += !ok;
	}

	/* to integer, from a denormal, and special values through the compiler */
	{
		volatile double dn = from_d(1), one = 1.0, zero = 0.0;
		volatile float fdn = from_s(1);
		int ok = (int)dn == 0 && (int)fdn == 0 && (double)fdn == 1.401298464324817e-45;
		double q = one / zero, q2 = -one / zero, q3 = zero / zero;

		printf("to int, widen: %s\n", ok ? "ok" : "FAIL");
		tests++;
		fails += !ok;
		ok = bits_d(q) == 0x7ff0000000000000ULL && bits_d(q2) == 0xfff0000000000000ULL &&
		     IS_NAN_D(bits_d(q3));
		printf("1/0 %llx -1/0 %llx 0/0 %llx: %s\n", (unsigned long long)bits_d(q),
		       (unsigned long long)bits_d(q2), (unsigned long long)bits_d(q3), ok ? "ok" : "FAIL");
		tests++;
		fails += !ok;
	}

	/* FZ: tiny results flush to +0, denormal operands are still handled */
	{
		volatile double mn = from_d(0x0010000000000000ULL), half = 0.5, dn = from_d(1), two = 2.0;
		uint64_t r1, r2;

		set_fsr(base | 1);
		r1 = bits_d(mn * half);
		r2 = bits_d(dn + mn);
		set_fsr(base);
		printf("FZ: tiny %llx, denormal operand %llx\n", (unsigned long long)r1, (unsigned long long)r2);
		tests += 2;
		fails += r1 != 0;
		fails += r2 != 0x0010000000000001ULL;
		(void)two;
	}

	/* the status must not linger: an instruction after a fixed result still works */
	{
		volatile double mn = from_d(0x0010000000000000ULL), half = 0.5;
		double a = mn * half, b = a * 2.0;

		tests++;
		fails += bits_d(b) != 0x0010000000000000ULL;
	}

	printf("FP traps: %d tests, %d failures: %s\n", tests, fails, fails ? "FAILED" : "PASSED");
	return fails != 0;
}
