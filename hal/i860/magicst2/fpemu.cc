// SPDX-License-Identifier: GPL-2.0-only
/*
 * Floating-point traps, from the Linux arch/i860/kernel/fpemu.c, after the protocol of the Stardent SVR4 kernel handler
 * (no manual was available, see the project's tmp/notes/fp-trap.md).
 *
 * Source exception: an operand is NaN, infinity or denormal, or frcp/frsqr has
 * no result. fir is the unexecuted instruction: emulate it here and set PSR.KNF,
 * which kills it on resume. Result exception: the instruction ran earlier, fir is
 * a later one; the entry code popped the value with the exponent wrapped into
 * pipe.m[0] and pipe.a[0], RR names the register it was meant for.
 *
 * Everything is masked: the default IEEE result, no SIGFPE, as SVR4 does by
 * default. Integer arithmetic only, this runs on the kernel side of user FP state.
 *
 * Copyright (C) 2026 René Rebe <rene@exactco.de>
 */

#include "frame.h"

typedef uint32_t u32;
typedef int32_t s32;
typedef uint64_t u64;
typedef int64_t s64;
#define BIT_ULL(n)		(1ULL << (n))
#define GENMASK_ULL(h, l)	((~0ULL >> (63 - (h))) & (~0ULL << (l)))
#define typeof(x)		__typeof__(x)
#define EOPNOTSUPP		95
#define swap(a, b)		do { auto swap_tmp = (a); (a) = (b); (b) = swap_tmp; } while (0)
/* the frame with the Linux member names */
struct pt_regs {
	union {
		I860Frame user;
		struct {
			unsigned char head[FR_PIPE];
			FpPipe pipe;
		};
	};
};

#define FSR_RM_SHIFT	2
#define RM_NEAREST	0
#define RM_DOWN		1
#define RM_UP		2
#define RM_CHOP		3

#define FSR_MU		0x00000200
#define FSR_MO		0x00000400
#define FSR_MI		0x00000800
#define FSR_MA		0x00001000
#define FSR_AU		0x00002000
#define FSR_AO		0x00004000
#define FSR_AI		0x00008000
#define FSR_AA		0x00010000
#define FSR_RR_SHIFT	17
#define FSR_RR		0x003e0000
#define FSR_AE_SHIFT	22
#define FSR_AE		(7UL << FSR_AE_SHIFT)
#define FSR_MRP		0x10000000
#define FSR_ARP		0x20000000

/* A number being worked on: value = m * 2^(exp - 62), bit 62 of m set */
enum fp_class { FP_ZERO, FP_NORMAL, FP_INF, FP_NAN };

struct fp_num {
	enum fp_class cls;
	bool sign;
	int exp;
	u64 m;
	u64 raw;	/* NaN: the value as a double */
};

static const struct fp_fmt {
	int bias, p;	/* exponent bias, significand bits with the hidden one */
} fmt_s = { 127, 24 }, fmt_d = { 1023, 53 };

static u64 get_reg(const struct pt_regs *regs, unsigned int r, bool dbl)
{
	if (dbl)
		return regs->user.fpr[r & ~1u] | ((u64)regs->user.fpr[r | 1] << 32);
	return regs->user.fpr[r];
}

static void set_reg(struct pt_regs *regs, unsigned int r, bool dbl, u64 v)
{
	if (r < 2)			/* f0 and f1 read as zero */
		return;
	if (dbl) {
		regs->user.fpr[r & ~1u] = (u32)v;
		regs->user.fpr[r | 1] = v >> 32;
	} else {
		regs->user.fpr[r] = (u32)v;
	}
}

static struct fp_num unpack(u64 raw, bool dbl)
{
	struct fp_num n = { .raw = raw };
	u64 frac;
	int e;

	if (dbl) {
		n.sign = raw >> 63;
		e = (raw >> 52) & 0x7ff;
		frac = raw & GENMASK_ULL(51, 0);
		if (e == 0x7ff) {
			n.cls = frac ? FP_NAN : FP_INF;
			return n;
		}
		if (!e && !frac)
			return n;
		n.m = e ? frac | BIT_ULL(52) : frac;
		n.exp = (e ? e : 1) - 1023;
		n.m <<= 10;
	} else {
		n.sign = (raw >> 31) & 1;
		e = (raw >> 23) & 0xff;
		frac = raw & GENMASK_ULL(22, 0);
		if (e == 0xff) {
			n.cls = frac ? FP_NAN : FP_INF;
			/* as a double, quieted later */
			n.raw = ((u64)n.sign << 63) | GENMASK_ULL(62, 52) | (frac << 29);
			return n;
		}
		if (!e && !frac)
			return n;
		n.m = e ? frac | BIT_ULL(23) : frac;
		n.exp = (e ? e : 1) - 127;
		n.m <<= 39;
	}
	n.cls = FP_NORMAL;
	while (!(n.m & BIT_ULL(62))) {
		n.m <<= 1;
		n.exp--;
	}
	return n;
}

static u64 make_inf(bool sign, bool dbl)
{
	return dbl ? ((u64)sign << 63) | GENMASK_ULL(62, 52)
		   : ((u64)sign << 31) | GENMASK_ULL(30, 23);
}

static u64 make_max(bool sign, bool dbl)
{
	return dbl ? ((u64)sign << 63) | GENMASK_ULL(62, 53) | GENMASK_ULL(51, 0)
		   : ((u64)sign << 31) | GENMASK_ULL(30, 24) | GENMASK_ULL(22, 0);
}

static u64 make_nan(bool dbl)
{
	return dbl ? 0xfff8000000000000ULL : 0xffc00000ULL;
}

static u64 overflow_value(bool sign, bool dbl, int rm)
{
	switch (rm) {
	case RM_DOWN:
		return sign ? make_inf(sign, dbl) : make_max(sign, dbl);
	case RM_UP:
		return sign ? make_max(sign, dbl) : make_inf(sign, dbl);
	case RM_CHOP:
		return make_max(sign, dbl);
	default:
		return make_inf(sign, dbl);
	}
}

/* Add one to the kept bits? LOST holds the dropped bits, HALF the first of them */
static bool fp_round_up(bool sign, bool odd, u64 lost, u64 half, int rm)
{
	switch (rm) {
	case RM_NEAREST:
		return lost > half || (lost == half && odd);
	case RM_DOWN:
		return sign && lost;
	case RM_UP:
		return !sign && lost;
	default:
		return false;
	}
}

static u64 shift_sticky(u64 m, unsigned int n)
{
	if (n >= 64)
		return m != 0;
	return (m >> n) | ((m & (BIT_ULL(n) - 1)) != 0);
}

/* Round and pack M * 2^(EXP - 62), bit 62 of M set. FZ flushes underflow to +0 */
static u64 pack(bool sign, int exp, u64 m, bool dbl, int rm, bool fz)
{
	const struct fp_fmt *f = dbl ? &fmt_d : &fmt_s;
	unsigned int drop = 63 - f->p;
	int be = exp + f->bias;
	u64 lost, half, mant;

	if (be <= 0) {
		if (fz)
			return 0;
		/* subnormal: more bits drop, the exponent field stays 0 */
		m = shift_sticky(m, 1 - be);
		be = 0;
	}
	half = BIT_ULL(drop - 1);
	lost = m & (BIT_ULL(drop) - 1);
	mant = m >> drop;
	if (fp_round_up(sign, mant & 1, lost, half, rm))
		mant++;
	if (mant >> f->p) {		/* carried out: one bit more */
		mant >>= 1;
		be++;
	}
	if (be == 0 && mant >> (f->p - 1))
		be = 1;			/* rounded up to the smallest normal */
	if (be >= 2 * f->bias + 1)
		return overflow_value(sign, dbl, rm);

	mant &= BIT_ULL(f->p - 1) - 1;
	return ((u64)sign << (dbl ? 63 : 31)) | ((u64)be << (f->p - 1)) | mant;
}

static u64 nan_result(const struct fp_num *n, bool dbl)
{
	u64 q = n->raw | BIT_ULL(51);	/* quieted, the raw form is a double */

	if (dbl)
		return q;
	return ((q >> 63) << 31) | GENMASK_ULL(30, 23) | ((q >> 29) & GENMASK_ULL(22, 0));
}

static u64 do_add(struct fp_num a, struct fp_num b, bool sub, bool dbl, int rm, bool fz)
{
	u64 m;
	int exp;
	bool sign;

	if (sub)
		b.sign = !b.sign;
	if (a.cls == FP_NAN)
		return nan_result(&a, dbl);
	if (b.cls == FP_NAN)
		return nan_result(&b, dbl);
	if (a.cls == FP_INF || b.cls == FP_INF) {
		if (a.cls == FP_INF && b.cls == FP_INF && a.sign != b.sign)
			return make_nan(dbl);
		return make_inf(a.cls == FP_INF ? a.sign : b.sign, dbl);
	}
	if (a.cls == FP_ZERO && b.cls == FP_ZERO) {
		sign = a.sign == b.sign ? a.sign : rm == RM_DOWN;
		return (u64)sign << (dbl ? 63 : 31);
	}
	if (a.cls == FP_ZERO)
		a = b;
	else if (b.cls != FP_ZERO) {
		if (a.exp < b.exp || (a.exp == b.exp && a.m < b.m))
			swap(a, b);
		/* one guard bit below the sticky: m moves down one */
		exp = a.exp;
		a.m >>= 1;
		b.m = shift_sticky(b.m >> 1, a.exp - b.exp);
		if (a.sign == b.sign) {
			m = a.m + b.m;
		} else {
			m = a.m - b.m;
			if (!m)
				return (u64)(rm == RM_DOWN) << (dbl ? 63 : 31);
		}
		a.m = m;
		a.exp = exp + 1;
		while (!(a.m & BIT_ULL(62))) {
			a.m <<= 1;
			a.exp--;
		}
	}
	return pack(a.sign, a.exp, a.m, dbl, rm, fz);
}

static u64 do_mul(const struct fp_num *a, const struct fp_num *b, bool dbl, int rm, bool fz)
{
	bool sign = a->sign != b->sign;
	u64 al = (u32)a->m, ah = a->m >> 32, bl = (u32)b->m, bh = b->m >> 32;
	u64 ll, lh, hl, hh, mid, hi, lo, m;
	int exp;

	if (a->cls == FP_NAN)
		return nan_result(a, dbl);
	if (b->cls == FP_NAN)
		return nan_result(b, dbl);
	if (a->cls == FP_INF || b->cls == FP_INF) {
		if (a->cls == FP_ZERO || b->cls == FP_ZERO)
			return make_nan(dbl);
		return make_inf(sign, dbl);
	}
	if (a->cls == FP_ZERO || b->cls == FP_ZERO)
		return (u64)sign << (dbl ? 63 : 31);

	ll = al * bl;
	lh = al * bh;
	hl = ah * bl;
	hh = ah * bh;
	mid = (ll >> 32) + (u32)lh + (u32)hl;
	lo = (mid << 32) | (u32)ll;
	hi = hh + (lh >> 32) + (hl >> 32) + (mid >> 32);

	/* two bits 62 multiplied: the product's top bit is 124 or 125 */
	exp = a->exp + b->exp;
	if (hi & BIT_ULL(61)) {		/* bit 125 */
		m = (hi << 1) | (lo >> 63);
		lo <<= 1;
		exp++;
	} else {
		m = (hi << 2) | (lo >> 62);
		lo <<= 2;
	}
	return pack(sign, exp, m | (lo != 0), dbl, rm, fz);
}

/* frcp: the hardware gives only an approximation, the exact value is fine */
static u64 do_frcp(const struct fp_num *a, bool dbl, int rm, bool fz)
{
	u64 rem = BIT_ULL(62), q = 0;
	int i, exp = -a->exp;

	if (a->cls == FP_NAN)
		return nan_result(a, dbl);
	if (a->cls == FP_ZERO)
		return make_inf(a->sign, dbl);
	if (a->cls == FP_INF)
		return (u64)a->sign << (dbl ? 63 : 31);

	for (i = 0; i <= 62; i++) {
		q <<= 1;
		if (rem >= a->m) {
			rem -= a->m;
			q |= 1;
		}
		rem <<= 1;
	}
	while (!(q & BIT_ULL(62))) {
		q <<= 1;
		exp--;
	}
	return pack(a->sign, exp, q | (rem != 0), dbl, rm, fz);
}

/* frsqr: 1 / sqrt(x), also an approximation in hardware */
static u64 do_frsqr(const struct fp_num *a, bool dbl, int rm, bool fz)
{
	struct fp_num r = { .cls = FP_NORMAL };
	u64 v, root = 0, bit = BIT_ULL(62), m;
	int exp = a->exp;

	if (a->cls == FP_NAN)
		return nan_result(a, dbl);
	if (a->cls == FP_ZERO)
		return make_inf(false, dbl);
	if (a->sign)
		return make_nan(dbl);
	if (a->cls == FP_INF)
		return 0;

	/* the square root of m with 31 significant bits is plenty */
	m = a->m;
	if (exp & 1) {
		v = m >> 1;
		exp++;
	} else {
		v = m;
	}
	while (bit > v)
		bit >>= 2;
	while (bit) {
		if (v >= root + bit) {
			v -= root + bit;
			root = (root >> 1) + bit;
		} else {
			root >>= 1;
		}
		bit >>= 2;
	}
	r.m = root;
	r.exp = (exp - 62) / 2 + 62;	/* exp - 62 is even */
	while (!(r.m & BIT_ULL(62))) {
		r.m <<= 1;
		r.exp--;
	}
	return do_frcp(&r, dbl, rm, fz);
}

/* To the low 32 bits: fix rounds by RM, ftrunc chops */
static u64 do_fix(const struct fp_num *a, bool dbl, int rm)
{
	u64 mant, lost, half;
	int shift;

	if (a->cls == FP_NAN || a->cls == FP_INF)
		return make_nan(true);
	if (a->cls == FP_ZERO)
		return 0;

	shift = 62 - a->exp;
	if (shift <= 0)
		return make_nan(true);
	if (shift > 63) {
		mant = 0;
		lost = 1;
		half = BIT_ULL(63);
	} else {
		mant = a->m >> shift;
		lost = a->m & (BIT_ULL(shift) - 1);
		half = BIT_ULL(shift - 1);
	}
	if (fp_round_up(a->sign, mant & 1, lost, half, rm))
		mant++;
	return (u32)(a->sign ? -(s64)mant : (s64)mant);
}

/* a > b; both are not NaN */
static bool fp_greater(const struct fp_num *a, const struct fp_num *b)
{
	int mag;

	if (a->cls == FP_ZERO && b->cls == FP_ZERO)
		return false;
	if (a->cls != FP_ZERO && b->cls != FP_ZERO && a->sign != b->sign)
		return b->sign;
	if (a->cls == FP_ZERO)
		return b->sign;
	if (b->cls == FP_ZERO)
		return !a->sign;

	if (a->cls == FP_INF || b->cls == FP_INF)
		mag = (a->cls == FP_INF) - (b->cls == FP_INF);
	else if (a->exp != b->exp)
		mag = a->exp > b->exp ? 1 : -1;
	else
		mag = a->m == b->m ? 0 : a->m > b->m ? 1 : -1;
	return a->sign ? mag < 0 : mag > 0;
}

/*
 * Pending result exception: the value popped at entry, RR its register. Mask
 * status bits follow the hardware, per pipeline unit.
 */
bool i860_fp_result_pending(u32 fsr)
{
	return (fsr & FSR_FTE) &&
	       ((fsr & (FSR_MU | FSR_MO | FSR_AU | FSR_AO)) ||
		((fsr & FSR_TI) && (fsr & (FSR_MI | FSR_AI))));
}

/* The value has a wrapped exponent. Return it as a denormal, rounded by RM */
static u64 denormalize(u64 val, bool dbl, bool adder, u32 fsr, int rm)
{
	unsigned int ebits = dbl ? (val >> 52) & 0x7ff : (val >> 23) & 0xff;
	bool sign = dbl ? val >> 63 : (val >> 31) & 1;
	u64 m = dbl ? (val & GENMASK_ULL(51, 0)) | BIT_ULL(52)
		    : (val & GENMASK_ULL(22, 0)) | BIT_ULL(23);
	int e = ebits;

	/* single: the adder has 3 more bits in AE, a product is always in range */
	if (!dbl)
		e |= (adder ? (fsr >> FSR_AE_SHIFT) & 7 : 7) << 8;
	if (ebits || (!dbl && adder && e))
		e -= 2048;
	else
		e = 0;

	/* e is the biased exponent, zero or below */
	m <<= dbl ? 10 : 39;
	return pack(sign, e - (dbl ? 1023 : 127), m, dbl, rm, false);
}

#define FSR_MSTAT	(FSR_MU | FSR_MO | FSR_MI | FSR_MA)
#define FSR_ASTAT	(FSR_AU | FSR_AO | FSR_AI | FSR_AA | FSR_AE)

static void fp_result(struct pt_regs *regs)
{
	u32 fsr = regs->user.fsr;
	unsigned int rr = (fsr & FSR_RR) >> FSR_RR_SHIFT;
	int rm = (fsr >> FSR_RM_SHIFT) & 3;
	u64 m3 = regs->pipe.m[0][0] | ((u64)regs->pipe.m[0][1] << 32);
	u64 a3 = regs->pipe.a[0][0] | ((u64)regs->pipe.a[0][1] << 32);
	bool mdbl = fsr & FSR_MRP, adbl = fsr & FSR_ARP;

	if (fsr & FSR_MO)
		m3 = overflow_value(mdbl ? m3 >> 63 : (m3 >> 31) & 1, mdbl, rm);
	else if (fsr & FSR_MU)
		m3 = denormalize(m3, mdbl, false, fsr, rm);
	if (fsr & (FSR_MO | FSR_MU))
		set_reg(regs, rr, mdbl, m3);
	if (fsr & FSR_AO)
		a3 = overflow_value(adbl ? a3 >> 63 : (a3 >> 31) & 1, adbl, rm);
	else if (fsr & FSR_AU)
		a3 = denormalize(a3, adbl, true, fsr, rm);
	if (fsr & (FSR_AO | FSR_AU))
		set_reg(regs, rr, adbl, a3);

	/* as SVR4: the result goes on through the last stage, for a pipelined pop; only RR is set */
	regs->pipe.m[0][0] = (u32)m3;
	regs->pipe.m[0][1] = m3 >> 32;
	regs->pipe.a[0][0] = (u32)a3;
	regs->pipe.a[0][1] = a3 >> 32;
	regs->pipe.fsr[0] &= ~(FSR_MSTAT | FSR_ASTAT);

	/* an inexact result is only recorded once: TI off, as for a masked one */
	regs->user.fsr = fsr & ~(FSR_TI | FSR_MU | FSR_MO | FSR_MI | FSR_MA | FSR_AU | FSR_AO |
				 FSR_AI | FSR_AA | FSR_MRP | FSR_ARP | FSR_RR);
}

/* What the instruction would do to its pipe: last stage to FDEST, RES into the first. */
static void fp_pipe_advance(struct pt_regs *regs, bool mul, unsigned int stages,
			    unsigned int fdest, u64 res, bool r)
{
	u32 (*st)[2] = mul ? regs->pipe.m : regs->pipe.a;
	u32 prec = mul ? FSR_MRP : FSR_ARP;
	u32 mask = (mul ? FSR_MSTAT : FSR_ASTAT) | prec;
	bool last_dbl = regs->pipe.fsr[0] & prec;
	unsigned int i;

	set_reg(regs, fdest, last_dbl, st[0][0] | ((u64)st[0][1] << 32));
	for (i = 0; i + 1 < stages; i++) {
		st[i][0] = st[i + 1][0];
		st[i][1] = st[i + 1][1];
		regs->pipe.fsr[i] = (regs->pipe.fsr[i] & ~mask) | (regs->pipe.fsr[i + 1] & mask);
	}
	st[i][0] = (u32)res;
	st[i][1] = res >> 32;
	regs->pipe.fsr[i] = (regs->pipe.fsr[i] & ~mask) | (r ? prec : 0);
	/* RR of an earlier scalar result would get the value of a pending pipelined one */
	regs->user.fsr &= ~FSR_RR;
}

/* What a dual operation reads, by the low bits of its opcode: multiplier, adder */
enum { DSRC1, DSRC2, DKR, DKI, DT, DMP, DAP };
static const struct {
	unsigned char m1, m2, a1, a2, t, k;
} dual_ops[16] = {
	{ DKR, DSRC2, DSRC1, DMP, 0, 0 }, { DKR, DSRC2, DT, DMP, 0, 1 },
	{ DKR, DSRC2, DSRC1, DAP, 1, 0 }, { DKR, DSRC2, DT, DAP, 1, 1 },
	{ DKI, DSRC2, DSRC1, DMP, 0, 0 }, { DKI, DSRC2, DT, DMP, 0, 1 },
	{ DKI, DSRC2, DSRC1, DAP, 1, 0 }, { DKI, DSRC2, DT, DAP, 1, 1 },
	{ DKR, DAP, DSRC1, DSRC2, 1, 0 }, { DSRC1, DSRC2, DAP, DMP, 0, 0 },
	{ DKR, DAP, DSRC1, DSRC2, 0, 0 }, { DSRC1, DSRC2, DT, DAP, 1, 0 },
	{ DKI, DAP, DSRC1, DSRC2, 1, 0 }, { DSRC1, DSRC2, DT, DMP, 0, 0 },
	{ DKI, DAP, DSRC1, DSRC2, 0, 0 }, { DSRC1, DSRC2, DT, DAP, 0, 0 },
};

static u64 pipe_val(const u32 v[2])
{
	return v[0] | ((u64)v[1] << 32);
}

static u64 dual_operand(struct pt_regs *regs, u32 insn, int which, bool pfam, bool dbl)
{
	u64 v;

	/* the entries with the adder pipe stand for the multiplier pipe in the other family */
	if (which == DAP && !pfam)
		which = DMP;
	switch (which) {
	case DSRC1:
		return get_reg(regs, (insn >> 11) & 31, dbl);
	case DSRC2:
		return get_reg(regs, (insn >> 21) & 31, dbl);
	case DKR:
		v = pipe_val(regs->pipe.kr);
		break;
	case DKI:
		v = pipe_val(regs->pipe.ki);
		break;
	case DT:
		v = pipe_val(regs->pipe.t);
		break;
	case DMP:
		v = pipe_val(regs->pipe.m[0]);
		break;
	default:
		v = pipe_val(regs->pipe.a[0]);
		break;
	}
	return dbl ? v : (u32)v;
}

/* Source exception on a dual operation: both results, T and KR or KI as it would load them. */
static int fp_dual_source(struct pt_regs *regs, u32 insn, int rm, bool fz)
{
	const typeof(dual_ops[0]) *d = &dual_ops[insn & 15];
	unsigned int fdest = (insn >> 16) & 31, fsrc1 = (insn >> 11) & 31;
	bool s = insn & 0x100, r = insn & 0x80, pfam = insn & 0x400, sub = insn & 0x10;
	struct fp_num m1 = unpack(dual_operand(regs, insn, d->m1, pfam, s), s);
	struct fp_num m2 = unpack(dual_operand(regs, insn, d->m2, pfam, s), s);
	struct fp_num a1 = unpack(dual_operand(regs, insn, d->a1, pfam, s), s);
	struct fp_num a2 = unpack(dual_operand(regs, insn, d->a2, pfam, s), s);
	u64 mres = do_mul(&m1, &m2, r, rm, fz);
	u64 ares = do_add(a1, a2, sub, r, rm, fz);
	u64 load = get_reg(regs, fsrc1, s);

	if (d->t) {
		regs->pipe.t[0] = regs->pipe.m[0][0];
		regs->pipe.t[1] = regs->pipe.m[0][1];
	}
	if (d->k) {
		u32 *k = d->m1 == DKI ? regs->pipe.ki : regs->pipe.kr;

		k[0] = (u32)load;
		if (s)
			k[1] = load >> 32;
	}
	/* fdest takes the last stage of one pipe, by the family */
	fp_pipe_advance(regs, true, s ? 2 : 3, pfam ? 0 : fdest, mres, r);
	fp_pipe_advance(regs, false, 3, pfam ? fdest : 0, ares, r);
	return 0;
}

/* Source exception on the instruction INSN: result in the registers or CC */
static int fp_source(struct pt_regs *regs, u32 insn)
{
	u32 fsr = regs->user.fsr;
	unsigned int op = insn & 0x7f, fdest = (insn >> 16) & 31;
	unsigned int fsrc1 = (insn >> 11) & 31, fsrc2 = (insn >> 21) & 31;
	bool s = insn & 0x100, r = insn & 0x80, fz = fsr & FSR_FZ;
	int rm = (fsr >> FSR_RM_SHIFT) & 3;
	struct fp_num a = unpack(get_reg(regs, fsrc1, s), s);
	struct fp_num b = unpack(get_reg(regs, fsrc2, s), s);
	u64 res;

	if (op < 0x20)
		return fp_dual_source(regs, insn, rm, fz);

	/* the compares have only a pipelined format */
	if ((insn & 0x400) && op != 0x20 && op != 0x30 && op != 0x31 && op != 0x34 && op != 0x35)
		return -EOPNOTSUPP;

	switch (op) {
	case 0x20:
		res = do_mul(&a, &b, r, rm, fz);
		break;
	case 0x22:
		res = do_frcp(&b, r, rm, fz);
		break;
	case 0x23:
		res = do_frsqr(&b, r, rm, fz);
		break;
	case 0x30:
	case 0x31:
		res = do_add(a, b, op & 1, r, rm, fz);
		break;
	case 0x32:
		res = do_fix(&a, r, rm);
		break;
	case 0x3a:
		res = do_fix(&a, r, RM_CHOP);
		break;
	case 0x33:
		switch (a.cls) {
		case FP_NAN:
			res = nan_result(&a, r);
			break;
		case FP_INF:
			res = make_inf(a.sign, r);
			break;
		case FP_ZERO:
			res = (u64)a.sign << (r ? 63 : 31);
			break;
		default:
			res = pack(a.sign, a.exp, a.m, r, rm, fz);
		}
		break;
	case 0x34:
	case 0x35: {
		bool cc = false;

		if (a.cls != FP_NAN && b.cls != FP_NAN) {
			if (op == 0x34)
				cc = fp_greater(&a, &b);
			else
				cc = !fp_greater(&a, &b) && !fp_greater(&b, &a);
		}
		regs->user.psr = cc ? regs->user.psr | PSR_CC : regs->user.psr & ~PSR_CC;
		return 0;
	}
	default:
		return -EOPNOTSUPP;
	}
	if (insn & 0x400)
		fp_pipe_advance(regs, op == 0x20, op == 0x20 && s ? 2 : 3, fdest, res, r);
	else
		set_reg(regs, fdest, r, res);
	return 0;
}

void i860_fp_result(I860Frame *f)
{
	fp_result(reinterpret_cast<struct pt_regs *>(f));
}

int i860_fp_source(I860Frame *f, u32 insn)
{
	return fp_source(reinterpret_cast<struct pt_regs *>(f), insn);
}
