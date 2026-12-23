// Host test: shader operations on doubles, in the interpreter and lowered to fewer operations, against the host's arithmetic
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "core/shader/fmath.h"
#include "core/shader/interp.h"
#include "core/shader/ir.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
using namespace gpu::shader;

static uint64_t bits(double d) { uint64_t u; memcpy(&u, &d, 8); return u; }
static double dbl(uint64_t u) { double d; memcpy(&d, &u, 8); return d; }
static uint32_t fbits(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static float flt(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }
static uint64_t seed = 0x9e3779b97f4a7c15u;
static uint64_t rnd() { seed ^= seed << 13, seed ^= seed >> 7, seed ^= seed << 17; return seed * 0x2545f4914f6cdd1du; }
static bool denormal(double d) { return d != 0 && fabs(d) < 0x1p-1022; }
static double flush(double d) { return denormal(d) ? copysign(0.0, d) : d; }
static float flushf(float f) { return f != 0 && fabsf(f) < 0x1p-126f ? copysignf(0.0f, f) : f; }

static constexpr uint32_t b(Op o) { return double_bit(o); }
static constexpr uint32_t kCmp = b(Op::kDLt) | b(Op::kDGe) | b(Op::kDEq) | b(Op::kDNe);
static constexpr uint32_t kConv = b(Op::kF2D) | b(Op::kI2D) | b(Op::kU2D) | b(Op::kD2F) | b(Op::kD2I) | b(Op::kD2U);
struct Config {
    const char* name;
    bool lower;
    uint32_t native;
    bool in_turn = false;
    float rough = 0; // relative error added to single precision functions
    float stated = 0x1p-14f; // error the backend states
    bool beyond = false; // more of it than lower_doubles() allows: the limit has to show
};
static const Config kConfigs[] = {
    {"interpreter", false, 0},
    {"integers", true, 0},
    {"add mul mad", true, b(Op::kDAdd) | b(Op::kDMul) | b(Op::kDMad) | kCmp | kConv},
    {"with fma", true, b(Op::kDAdd) | b(Op::kDMul) | b(Op::kDMad) | b(Op::kDFma) | kCmp | kConv},
    {"add mul", true, b(Op::kDAdd) | b(Op::kDMul)},
    {"add", true, b(Op::kDAdd)},
    {"all but fma", true, ~b(Op::kDFma)},
    {"integers in turn", true, 0, true},
    {"integers, rough functions", true, 0, false, 0x1.8p-22f},
    {"integers, rough functions down", true, 0, false, -0x1.8p-22f},
    {"add mul mad, rough functions", true, b(Op::kDAdd) | b(Op::kDMul) | b(Op::kDMad) | kCmp | kConv, false, 0x1.8p-22f},
    {"add mul mad, start values up by 2^-14", true, b(Op::kDAdd) | b(Op::kDMul) | b(Op::kDMad) | kCmp | kConv, false, 0x1p-14f},
    {"add mul mad, start values down by 2^-14", true, b(Op::kDAdd) | b(Op::kDMul) | b(Op::kDMad) | kCmp | kConv, false, -0x1p-14f},
    {"add mul mad, start values up by 2^-13", true, b(Op::kDAdd) | b(Op::kDMul) | b(Op::kDMad) | kCmp | kConv, false, 0x1p-13f, 0x1p-14f, true},
    {"add mul mad, start values down by 2^-13", true, b(Op::kDAdd) | b(Op::kDMul) | b(Op::kDMad) | kCmp | kConv, false, -0x1p-13f, 0x1p-14f, true},
#define FINE(text, fma, up, beyond) {text, true, b(Op::kDAdd) | b(Op::kDMul) | b(Op::kDMad) | fma | kCmp | kConv, false, up, 0x1p-22f, beyond}
    FINE("fine, exact functions", 0, 0, false), FINE("fine, up by 2^-22", 0, 0x1p-22f, false), FINE("fine, down by 2^-22", 0, -0x1p-22f, false),
    FINE("fine with fma, up by 2^-22", b(Op::kDFma), 0x1p-22f, false), FINE("fine with fma, down by 2^-22", b(Op::kDFma), -0x1p-22f, false),
    FINE("with fma, fine, up by 2^-16", b(Op::kDFma), 0x1p-16f, true), FINE("with fma, fine, down by 2^-16", b(Op::kDFma), -0x1p-16f, true),
    {"with fma, start values up by 2^-14", true, b(Op::kDAdd) | b(Op::kDMul) | b(Op::kDMad) | b(Op::kDFma) | kCmp | kConv, false, 0x1p-14f},
    {"with fma, start values down by 2^-14", true, b(Op::kDAdd) | b(Op::kDMul) | b(Op::kDMad) | b(Op::kDFma) | kCmp | kConv, false, -0x1p-14f},
};
static uint32_t select_config = ~0u;

static std::vector<uint64_t> specials() {
    std::vector<uint64_t> v;
    const double d[] = {0.0, 0x1p-1074, 0x1.fffffffffffffp-1023, 0x1p-1022, 0x1.0000000000001p-1022, 0x1p-1021, 0x1.fffffffffffffp1023, 0x1p1023,
        0x1p-149, 0x1p-126, 0x1.fffffep-127, 0x1.fffffefffffffp-127, 0x1.ffffffp-127, 0x1.fffffep127, 0x1.fffffefffffffp127, 0x1.ffffffp127, 0x1p128, 1.0, 0x1.0000000000001p0, 0x1.fffffffffffffp-1,
        0.5, 0x1.fffffffffffffp-2, 0x1.0000000000001p-1, 1.5, 2.5, 3.5, 0.75, 2.0, 3.0, 10.0, 0.1, 1.0 / 3, 4503599627370495.5, 4503599627370496.0, 4503599627370497.0, 4503599627370494.5,
        2251799813685247.75, 2251799813685248.5, 2251799813685249.5, 9007199254740991.0, 9007199254740992.0, 2147483647.0, 2147483648.0, 2147483647.5, 2147483649.0, 4294967295.0, 4294967295.5,
        4294967296.0, 1048575.5, 1048576.5, 1048577.5, 2097151.5, 2097152.5, 4194304.5, 0x1.000001p0, 0x1.000003p0, 0x1.0000010000001p0, 0x1.000000fffffffp0, 0x1p-53, 0x1p-54, 0x1p-52, 0x1.0000000000001p-53, 1e300, 1e-300};
    for (double x : d) v.push_back(bits(x)), v.push_back(bits(-x));
    v.push_back(bits(INFINITY)), v.push_back(bits(-INFINITY));
    v.push_back(0x7ff8000000000000u), v.push_back(0xfff8000000000000u), v.push_back(0x7ff0000000000001u), v.push_back(0x7ff8000100000000u);
    return v;
}
static const std::vector<uint64_t> kSpecial = specials();

static double random_double(double near) {
    const uint64_t r = rnd();
    switch (rnd() % 8) {
    case 0: return dbl(rnd());
    case 1: return dbl(kSpecial[r % kSpecial.size()]);
    case 2: { // few bits set: exact results and ties
        uint64_t m = 0;
        for (int i = 0; i < 3; ++i) m |= uint64_t{1} << rnd() % 52;
        return dbl(m | (1023 - 60 + rnd() % 120) << 52 | r >> 63 << 63);
    }
    case 3: { // close to the other operand: cancellation
        const uint64_t n = bits(near) + static_cast<uint64_t>(static_cast<int64_t>(r) >> (rnd() % 62));
        return dbl(rnd() & 1 ? n : n ^ uint64_t{1} << 63);
    }
    case 4: return dbl((r >> 12) | (1023 - 3 + rnd() % 6) << 52 | (r & 1) << 63);
    case 5: return dbl(((r >> 12) & ~uint64_t{0} << rnd() % 52) | (1023 + rnd() % 56) << 52 | (r & 1) << 63); // with few places
    case 6: { // runs of ones and zeros
        const uint64_t lo = rnd() % 52, m = (~uint64_t{0} << lo) & ((uint64_t{1} << 52) - 1);
        return dbl((rnd() & 1 ? m : m ^ ((uint64_t{1} << 52) - 1)) | (1023 - 30 + rnd() % 60) << 52 | r >> 63 << 63);
    }
    default: { // exponents within 60 of the other operand
        const int64_t e = static_cast<int64_t>(bits(near) >> 52 & 0x7ff) + static_cast<int64_t>(rnd() % 121) - 60;
        return dbl((r >> 12) | static_cast<uint64_t>(e < 0 ? 0 : e > 2046 ? 2046 : e) << 52 | (r & 1) << 63);
    }
    }
}

static double round_even(double x) { return nearbyint(x); }
static uint32_t d2i(double x) { return std::isnan(x) ? 0u : x >= 2147483647.0 ? 0x7fffffffu : x <= -2147483648.0 ? 0x80000000u : static_cast<uint32_t>(static_cast<int32_t>(x)); }
static uint32_t d2u(double x) { return !(x > 0) ? 0u : x >= 4294967295.0 ? ~0u : static_cast<uint32_t>(x); }

// The result of the IEEE operation, bits of a double or of a 32-bit value
static uint64_t expect(Op o, double x, double y, double z, uint32_t w) {
    auto mask = [](bool t) -> uint64_t { return t ? ~0u : 0u; };
    switch (o) {
    case Op::kDAdd: return bits(x + y);
    case Op::kDMul: return bits(x * y);
    case Op::kDMad: { volatile double p = x * y; return bits(p + z); }
    case Op::kDFma: return bits(fma(x, y, z));
    case Op::kDDiv: return bits(x / y);
    case Op::kDRcp: return bits(1.0 / x);
    case Op::kDSqrt: return bits(sqrt(x));
    case Op::kDRsq: return bits(1.0 / sqrt(x));
    case Op::kDMin: return bits(y < x ? y : x);
    case Op::kDMax: return bits(y > x ? y : x);
    case Op::kDFloor: return bits(floor(x));
    case Op::kDCeil: return bits(ceil(x));
    case Op::kDTrunc: return bits(trunc(x));
    case Op::kDRound: return bits(round_even(x));
    case Op::kDFract: { const double r = x - floor(x); return bits(r >= 1.0 ? 0x1.fffffffffffffp-1 : r); }
    case Op::kDSign: return bits(x > 0 ? 1.0 : x < 0 ? -1.0 : 0.0);
    case Op::kF2D: return bits(static_cast<double>(flt(w)));
    case Op::kI2D: return bits(static_cast<double>(static_cast<int32_t>(w)));
    case Op::kU2D: return bits(static_cast<double>(w));
    case Op::kDLt: return mask(x < y);
    case Op::kDGe: return mask(x >= y);
    case Op::kDEq: return mask(x == y);
    case Op::kDNe: return mask(x != y);
    case Op::kD2F: return fbits(static_cast<float>(x));
    case Op::kD2I: return d2i(x);
    case Op::kD2U: return d2u(x);
    default: return 0;
    }
}

static bool approximate(Op o) { return o == Op::kDDiv || o == Op::kDRcp || o == Op::kDSqrt || o == Op::kDRsq; }
// Error in units of the last place of the exact result
static double ulps(Op o, double x, double y, double got) {
    const long double lx = x, e = o == Op::kDDiv ? lx / y : o == Op::kDRcp ? 1.0L / lx : o == Op::kDSqrt ? sqrtl(lx) : 1.0L / sqrtl(lx);
    const double d = static_cast<double>(e);
    const long double ulp = std::isfinite(d) && fabs(d) >= 0x1p-1022 ? ldexpl(1.0L, ilogb(d) - 52) : 0x1p-1074L;
    return static_cast<double>(fabsl((got - e) / ulp));
}

static bool same(uint64_t a, uint64_t e) { return a == e || (std::isnan(dbl(a)) && std::isnan(dbl(e))); }
static bool zero_like(uint64_t a) { return !(a << 1); }

struct Stats {
    uint64_t checks = 0, fails = 0;
    double ulp = 0;
};

static bool accept(Op o, bool lowered, bool loose, bool sat, double x, double y, double z, uint32_t w, uint64_t got, Stats& st) {
    if (!double_result(o)) {
        for (int f = 0; f < (lowered ? 2 : 1); ++f) {
            if (f) x = flush(x), y = flush(y);
            const uint64_t e = expect(o, x, y, z, w);
            if (o == Op::kD2F) {
                const uint32_t g = static_cast<uint32_t>(got), ee = static_cast<uint32_t>(e);
                if (g == ee || (std::isnan(flt(g)) && std::isnan(x))) return true;
                if (lowered && fabs(x) < 0x1p-126 && !(g << 1) && g >> 31 == ee >> 31) return true;
            } else if (got == e || (std::isnan(x) && (o == Op::kD2I || o == Op::kD2U))) {
                return true;
            }
        }
        return false;
    }
    if (approximate(o) && !sat && std::isfinite(dbl(got)) && fabs(dbl(got)) >= 0x1p-1022 && x != 0 && y != 0 && !denormal(x) && !denormal(y)) {
        const double u = ulps(o, x, y, dbl(got));
        if (u < 100 && u > st.ulp) st.ulp = u;
    }
    const bool nan = (double_sources(o) && std::isnan(x)) || (op_info(o).srcs > 1 && std::isnan(y)) || (op_info(o).srcs > 2 && std::isnan(z));
    for (int f = 0; f < (lowered ? 4 : 1); ++f) {
        double a = x, c = y, d = z;
        uint32_t v = w;
        if (f & 1) a = flush(a), c = flush(c), d = flush(d), v = o == Op::kF2D ? fbits(flushf(flt(v))) : v;
        uint64_t e = expect(o, a, c, d, v);
        // what is below the normal numbers before it is rounded may be 0, even if it rounds to the smallest of them
        const __float128 prod = static_cast<__float128>(a) * c, total = o == Op::kDMul ? prod : prod + d;
        const bool tiny = prod != 0 && prod < 0x1p-1022 && prod > -0x1p-1022;
        if (o == Op::kDMad && f == 2 && (denormal(a) || denormal(c))) e = bits(flush(a) * flush(c) + d);
        if (o == Op::kDMad && (f & 2) && tiny) e = bits(copysign(0.0, static_cast<double>(prod)) + d);
        if ((o == Op::kDMul || o == Op::kDFma) && lowered && zero_like(got) && total < 0x1p-1022 && total > -0x1p-1022 && got >> 63 == e >> 63) return true;
        if (sat) {
            const double s = dbl(e);
            if (std::isnan(s)) return true;
            // an approximate result next to the limit
            e = bits(s > 1.0 ? 1.0 : s > 0.0 ? s : 0.0);
            if (zero_like(got) && zero_like(e)) return true;
        }
        if (same(got, e)) return true;
        if (denormal(dbl(e)) && lowered && zero_like(got) && (got >> 63 == e >> 63 || sat)) return true;
        if ((o == Op::kDMin || o == Op::kDMax) && ((nan && (same(got, bits(a)) || same(got, bits(c)) || sat)) || (a == 0 && c == 0 && zero_like(got)))) return true;
        if (o == Op::kDSign && (std::isnan(a) || (a == 0 && zero_like(got)) || (denormal(a) && fabs(dbl(got)) == 1.0))) return true;
        if (o == Op::kDMad && !std::isnan(dbl(e)) && same(got, bits(sat ? fmin(fmax(fma(a, c, d), 0.0), 1.0) : fma(a, c, d)))) return true;
        if (o == Op::kDRsq && a == 0 && std::isinf(dbl(got))) return true;
        // quotients of denormals and those that are denormal have no limit, nor the flushed factor of an approximate one
        if (approximate(o) && loose) {
            const double r = dbl(e), g = dbl(got);
            if (std::isfinite(g) && std::isfinite(r) && r != 0) {
                const double u = ulps(o, a, c, g);
                const bool normal = fabs(r) >= 0x1p-1022 && !sat;
                if (u <= 2.5) return true;
                if (!normal && fabs(g - r) <= 0x1p-1020) return true;
                if (sat && fabs(g - r) <= 0x1p-52) return true;
            }
            if (std::isinf(g) && fabs(r) >= 0x1.ffffffffffffdp1023 && std::signbit(g) == std::signbit(r)) return true;
            if (std::isinf(r) && fabs(g) >= 0x1.ffffffffffffdp1023 && std::signbit(g) == std::signbit(r)) return true;
        }
    }
    return false;
}

struct Shape {
    uint8_t mask = 3, swz[3] = {kSwzId, kSwzId, kSwzId};
    bool neg[3] = {}, abs[3] = {}, sat = false, alias = false, rel = false, rel_dst = false, constant[3] = {};
    double value[3][2] = {};
};

static void build(Module& m, Op o, const Shape& s) {
    m.stage = Stage::kVertex;
    uint32_t in[3];
    for (uint32_t i = 0; i < 3; ++i) in[i] = m.input(Sem::kGeneric, static_cast<uint8_t>(i));
    const uint32_t out = m.output(Sem::kGeneric, 0), pos = m.output(Sem::kPosition);
    const uint32_t fill = m.imm_u(0x11111111, 0x22222222, 0x33333333, 0x44444444), idx = m.imm_u(1, 2, 0, 0);
    const uint32_t arr = m.temp(4), x = m.temp();
    if (s.rel) m.array(arr, 4);
    for (uint32_t i = 0; i < 3; ++i) m.emit(Op::kMov, rdst(arr + i), isrc(in[i]));
    m.emit(Op::kMov, rdst(x), msrc(idx));
    const uint32_t t = s.alias ? arr : m.temp();
    if (!s.alias) m.emit(Op::kMov, rdst(t), msrc(fill));
    Src a[3];
    for (uint32_t i = 0; i < op_info(o).srcs; ++i) {
        a[i] = s.alias || s.rel ? rsrc(arr + i, s.swz[i]) : isrc(in[i], s.swz[i]);
        if (s.rel && i == 1) a[i].index = arr, a[i].rel = x, a[i].rel_comp = 0;
        if (s.rel && i == 2) a[i].index = arr + 1, a[i].rel = x, a[i].rel_comp = 0;
        if (s.constant[i]) {
            const uint64_t x0 = bits(s.value[i][0]), x1 = bits(s.value[i][1]);
            a[i] = msrc(m.imm_u(static_cast<uint32_t>(x0), static_cast<uint32_t>(x0 >> 32), static_cast<uint32_t>(x1), static_cast<uint32_t>(x1 >> 32)), s.swz[i]);
        }
        a[i].neg = s.neg[i], a[i].abs = s.abs[i];
    }
    Dst d = rdst(t, s.mask);
    d.sat = s.sat;
    const bool rd = s.rel && s.rel_dst && !s.alias;
    if (rd) d.index = arr, d.rel = x, d.rel_comp = 1, m.emit(Op::kMov, rdst(arr + 2), msrc(fill));
    m.emit(o, d, a[0], a[1], a[2]);
    if (rd) m.emit(Op::kMov, rdst(t), rsrc(arr + 2));
    m.emit(Op::kMov, odst(out), rsrc(t));
    m.emit(Op::kMov, odst(pos), rsrc(t));
}

struct Count {
    uint32_t ir = 0, scalar = 0, loop = 0; // loop: in scalar operations, also counted as often as they run
};
static Count count(const Module& m) {
    Count c;
    std::vector<uint32_t> runs{1};
    for (const Inst& i : m.code) {
        const uint32_t n = op_info(i.op).cls == OpClass::kCtl ? 1 : static_cast<uint32_t>(__builtin_popcount(i.dst.mask));
        if (i.op == Op::kLoop) { // its counter is set right before, the shift of the root starts with 2^27
            const Inst& p = (&i)[-1];
            const uint32_t v = m.imm[p.src[0].index * 4 + swz_comp(p.src[0].swizzle, 0)];
            runs.push_back(runs.back() * (v > 100 ? 4 : v));
        }
        ++c.ir, c.scalar += n, c.loop += n * runs.back();
        if (i.op == Op::kEndLoop) runs.pop_back();
    }
    return c;
}

static Stats run(Op o, const Config& cf, uint32_t shapes, uint32_t rounds, Count* sizes) {
    Stats st;
    for (uint32_t si = 0; si < shapes; ++si) {
        Shape s;
        if (si) {
            s.mask = static_cast<uint8_t>(1 + rnd() % 3);
            for (uint8_t& w : s.swz) w = double_sources(o) ? swz(rnd() & 1, rnd() & 1, 3, 2) : swz(rnd() & 3, rnd() & 3, 0, 0);
            for (int i = 0; i < 3; ++i) s.neg[i] = double_sources(o) && rnd() % 3 == 0, s.abs[i] = double_sources(o) && rnd() % 3 == 0;
            s.sat = double_result(o) && rnd() % 4 == 0, s.alias = rnd() % 3 == 0, s.rel = rnd() % 4 == 0, s.rel_dst = rnd() & 1;
            for (int i = 0; i < 3; ++i) {
                s.constant[i] = rnd() % 4 == 0;
                for (double& x : s.value[i]) x = rnd() & 1 ? random_double(1.0) : dbl(kSpecial[rnd() % kSpecial.size()]);
            }
            if (s.rel && s.rel_dst && op_info(o).srcs == 3) s.constant[2] = true; // its register is the destination
        }
        Module plain, low;
        build(plain, o, s);
        const char* err = nullptr;
        if (!validate(plain, &err)) printf("FAIL %s: %s\n", op_info(o).name, err), exit(1);
        if (cf.lower) {
            if (!lower_doubles(plain, cf.native, low, cf.in_turn, cf.stated) || !validate(low, &err)) printf("FAIL lowered %s: %s\n", op_info(o).name, err ? err : "memory"), exit(1);
            if (cf.rough != 0) {
                Module r;
                r.copy_header(low);
                const uint32_t scale = r.imm_f(1 + cf.rough, 1 + cf.rough, 1 + cf.rough, 1 + cf.rough);
                for (const Inst& i : low.code) {
                    r.code.push(i);
                    if (i.op == Op::kRcp || i.op == Op::kRsq || i.op == Op::kSqrt) r.emit(Op::kMul, i.dst, rsrc(i.dst.index), msrc(scale));
                }
                low = static_cast<Module&&>(r);
            }
            if (double_ops(low) & ~cf.native) printf("FAIL %s left in %s\n", op_info(o).name, cf.name), ++st.fails;
            if (!si && sizes) {
                const Count p = count(plain), l = count(low);
                *sizes = {l.ir - p.ir + 1, l.scalar - p.scalar + 2, l.loop - p.loop + 2};
            }
            if (si % 4 == 1 && (!compact_temps(low, nullptr, &err) || !validate(low, &err))) printf("FAIL compacted %s: %s\n", op_info(o).name, err), exit(1);
        }
        interp::Program* p = interp::create(cf.lower ? low : plain);
        if (!p) printf("FAIL create\n"), exit(1);
        interp::Machine mc;
        if (!mc.bind(p)) exit(1);
        const uint32_t nsrc = op_info(o).srcs;
        const uint32_t ns = static_cast<uint32_t>(kSpecial.size());
        uint32_t pairs = si ? 0 : (nsrc == 1 ? ns : ns * ns) / 32 + 1; // every pair of special values first
        uint32_t serial = 0;
        for (uint32_t r = 0; r < rounds + pairs; ++r) {
            uint64_t v[3][16][2];
            for (uint32_t l = 0; l < 16; ++l)
                for (uint32_t k = 0; k < 2; ++k, ++serial) {
                    if (r < pairs) {
                        v[0][l][k] = kSpecial[serial % ns], v[1][l][k] = kSpecial[serial / ns % ns], v[2][l][k] = kSpecial[rnd() % ns];
                    } else {
                        const double x = random_double(1.0), y = random_double(x);
                        v[0][l][k] = bits(x), v[1][l][k] = bits(y), v[2][l][k] = bits(random_double(rnd() & 1 ? x * y : y));
                        if (rnd() % 8 == 0) v[2][l][k] = bits(-(x * y));
                    }
                    if (!double_sources(o) && r >= pairs) {
                        const uint32_t f[] = {0, 1, 0x7fffffffu, 0x80000000u, ~0u, 0x7f800000u, 0xff800000u, 0x7fc00000u, 0x00800000u, 0x007fffffu, 0x3f800000u, 0x80000001u};
                        for (int h = 0; h < 2; ++h) {
                            uint32_t w = rnd() % 4 ? static_cast<uint32_t>(rnd()) >> (rnd() % 32) : f[rnd() % 12];
                            v[0][l][k] = h ? (v[0][l][k] & 0xffffffffu) | uint64_t{w} << 32 : w;
                        }
                    }
                }
            for (uint32_t i = 0; i < 3; ++i)
                for (uint32_t l = 0; l < 16; ++l)
                    for (uint32_t k = 0; k < 2; ++k)
                        mc.in(i, 0, l / 4)->v[2 * k][l % 4] = static_cast<uint32_t>(v[i][l][k]), mc.in(i, 0, l / 4)->v[2 * k + 1][l % 4] = static_cast<uint32_t>(v[i][l][k] >> 32);
            uint64_t before[16][2];
            memcpy(before, v[0], sizeof before);
            for (uint32_t i = 0; i < 3; ++i)
                if (s.constant[i])
                    for (auto& lane : v[i]) lane[0] = bits(s.value[i][0]), lane[1] = bits(s.value[i][1]);
            const uint32_t lanes = r % 5 == 4 ? static_cast<uint32_t>(rnd()) & 0xffff : 0xffff;
            mc.run(lanes, false);
            for (uint32_t l = 0; l < 16; ++l) {
                if (!(lanes >> l & 1)) continue;
                const uint32_t keep[4] = {0x11111111, 0x22222222, 0x33333333, 0x44444444};
                for (uint32_t k = 0; k < 2; ++k) {
                    auto word = [&](uint32_t c) { return mc.out(0, l / 4)->v[c][l % 4]; };
                    const bool dr = double_result(o);
                    if (!(s.mask >> k & 1)) {
                        for (uint32_t c = dr ? 2 * k : k; c < (dr ? 2 * k + 2 : k + 1); ++c) {
                            const uint32_t e = s.alias ? static_cast<uint32_t>(before[l][c / 2] >> 32 * (c % 2)) : keep[c];
                            if (word(c) != e && st.fails++ < 4) printf("FAIL %s wrote component %u\n", op_info(o).name, c);
                        }
                        continue;
                    }
                    double x[3];
                    uint32_t w = 0;
                    for (uint32_t i = 0; i < 3; ++i) {
                        uint64_t u = v[i][l][swz_comp(s.swz[i], static_cast<uint8_t>(k)) & 1];
                        if (s.abs[i]) u &= ~(uint64_t{1} << 63);
                        if (s.neg[i]) u ^= uint64_t{1} << 63;
                        x[i] = dbl(u);
                    }
                    const uint32_t c = swz_comp(s.swz[0], static_cast<uint8_t>(k));
                    w = static_cast<uint32_t>(v[0][l][c / 2] >> 32 * (c % 2));
                    const uint64_t got = dr ? word(2 * k) | uint64_t{word(2 * k + 1)} << 32 : word(k);
                    ++st.checks;
                    const bool loose = cf.lower && (o == Op::kDRsq || (cf.native & b(Op::kDMul))); // the integer code rounds correctly
                    if (!accept(o, cf.lower, loose, s.sat, x[0], x[1], x[2], w, got, st) && st.fails++ < 4 && !cf.beyond)
                        printf("FAIL %s %s%s(%a, %a, %a, %08x) = %016lx %a, not %016lx\n", cf.name, op_info(o).name, s.sat ? "_SAT" : "", x[0], x[1], x[2], w, got,
                               dr ? dbl(got) : 0.0, expect(o, x[0], x[1], x[2], w));
                }
            }
        }
        interp::destroy(p);
    }
    return st;
}

int main(int argc, char** argv) {
    const uint32_t rounds = argc > 1 ? static_cast<uint32_t>(atoi(argv[1])) : 300;
    if (argc > 2) select_config = 1u << atoi(argv[2]);
    uint64_t fails = 0, checks = 0;
    // bits that fall out of the 128-bit shift of the fused operation rarely decide a result
    for (uint32_t n = 0; n < 200; ++n)
        for (uint32_t i = 0; i < 500; ++i, ++checks) {
            const gpu::fmath::U128 v{i & 1 ? rnd() : 0, i & 2 ? rnd() << rnd() % 64 : uint64_t{1} << rnd() % 64}, r = gpu::fmath::shr_sticky(v, n);
            const unsigned __int128 w = static_cast<unsigned __int128>(v.hi) << 64 | v.lo, s = n > 127 ? 0 : w >> n;
            const unsigned __int128 e = s | (n > 127 ? w != 0 : s << n != w);
            if (r.hi != static_cast<uint64_t>(e >> 64) || r.lo != static_cast<uint64_t>(e)) ++fails;
        }
    if (fails) printf("FAIL shr_sticky\n");
    for (uint32_t c = 0; c < sizeof kConfigs / sizeof kConfigs[0]; ++c) {
        if (!(select_config >> c & 1)) continue;
        const Config& cf = kConfigs[c];
        printf("%s\n", cf.name);
        for (uint32_t k = static_cast<uint32_t>(Op::kDAdd); k <= static_cast<uint32_t>(Op::kD2U); ++k) {
            const Op o = static_cast<Op>(k);
            if (cf.lower && cf.native & double_bit(o)) continue;
            if (cf.beyond && (!approximate(o) || (o == Op::kDDiv && cf.stated < 0x1p-14f))) continue; // quotients always take 2^-14
            Count n;
            Stats st = run(o, cf, 40, rounds, &n);
            if (cf.beyond) st.fails = st.ulp <= 2.5;
            fails += st.fails, checks += st.checks;
            printf("  %-7s %10lu checks", op_info(o).name, st.checks);
            if (cf.lower) printf(", %4u instructions, %4u scalar, %4u run", n.ir, n.scalar, n.loop);
            if (st.ulp > 0) printf(", %.3f ulp", st.ulp);
            if (st.fails) printf(", %lu FAILED", st.fails);
            printf("\n");
        }
    }
    printf("%lu checks, %lu failed: FP64 TEST %s\n", checks, fails, fails ? "FAILED" : "PASS");
    return fails != 0;
}
