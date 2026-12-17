// Host test: fmath accuracy, interpreter op semantics, masked control flow, budget and random-module fuzzing
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "core/shader/fmath.h"
#include "core/shader/interp.h"
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <vector>

using namespace gpu::shader;
namespace ip = gpu::shader::interp;
namespace fm = gpu::fmath;

static int fails, checks;
#define CHECK(c)                                                                                                       \
    do {                                                                                                               \
        ++checks;                                                                                                      \
        if (!(c)) {                                                                                                    \
            printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c);                                                         \
            ++fails;                                                                                                   \
        }                                                                                                              \
    } while (0)

static uint32_t fb(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static float bf(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }

// ---- fmath accuracy against libm (double reference)
static double relerr(double got, double ref) {
    if (std::isnan(ref)) return std::isnan(got) ? 0 : 1;
    if (std::isinf(ref)) return got == ref ? 0 : 1;
    const double d = std::fabs(got - ref), m = std::fabs(ref);
    return m < 1e-30 ? d : d / m;
}

static void test_fmath() {
    std::mt19937 rng(1);
    auto uni = [&](float lo, float hi) { volatile float v = std::uniform_real_distribution<float>(lo, hi)(rng); return float(v); }; // no x87 excess precision
    double e_sin = 0, e_cos = 0, e_exp = 0, e_log = 0, e_pow = 0, e_sqrt = 0;
    for (int i = 0; i < 2000000; ++i) {
        const float x = uni(-100.0f, 100.0f);
        // sin/cos: absolute error relative to 1 (GLSL-style), relative for results away from 0
        e_sin = std::max(e_sin, std::fabs(fm::sin(x) - std::sin(double(x))));
        e_cos = std::max(e_cos, std::fabs(fm::cos(x) - std::cos(double(x))));
        const float ex = uni(-126.0f, 127.0f);
        e_exp = std::max(e_exp, relerr(fm::exp2(ex), std::exp2(double(ex))));
        const float lx = std::exp2(uni(-140.0f, 127.0f));
        const double lr = std::log2(double(lx));
        if (std::fabs(lr) > 1e-3) e_log = std::max(e_log, relerr(fm::log2(lx), lr));
        else e_log = std::max(e_log, std::fabs(fm::log2(lx) - lr));
        const float px = uni(0.001f, 100.0f), py = uni(-8.0f, 8.0f);
        e_pow = std::max(e_pow, relerr(fm::pow(px, py), std::pow(double(px), double(py))));
        e_sqrt = std::max(e_sqrt, relerr(fm::sqrt(lx), std::sqrt(double(lx))));
    }
    printf("fmath max err: sin %.2e cos %.2e exp2 %.2e log2 %.2e pow %.2e sqrt %.2e\n", e_sin, e_cos, e_exp, e_log, e_pow, e_sqrt);
    CHECK(e_sin < 2e-7 && e_cos < 2e-7 && e_exp < 2e-7 && e_log < 2e-7 && e_pow < 3e-7 && e_sqrt < 1e-7);
    // Rounding helpers: exhaustive over a dense range and special values
    for (int i = -200000; i <= 200000; ++i) {
        const float x = i * 0.0625f + (i % 7) * 1e-3f;
        if (fm::floor(x) != std::floor(x) || fm::ceil(x) != std::ceil(x) || fm::trunc(x) != std::trunc(x) ||
            fm::round_even(x) != std::nearbyint(x)) {
            CHECK(false);
            printf("  x=%g\n", x);
            break;
        }
    }
    CHECK(fm::round_even(2.5f) == 2.0f && fm::round_even(3.5f) == 4.0f && fm::round_even(-2.5f) == -2.0f);
    CHECK(fm::round_even(0.5f) == 0.0f && std::signbit(fm::round_even(-0.4f)) && fm::round_even(8388609.0f) == 8388609.0f);
    CHECK(std::isnan(fm::floor(NAN)) && fm::floor(-INFINITY) == -INFINITY && std::signbit(fm::trunc(-0.5f)));
    CHECK(fm::fract(-1e-10f) < 1.0f && fm::fract(1.25f) == 0.25f && fm::fract(-1.25f) == 0.75f);
    CHECK(fm::min(NAN, 1.0f) == 1.0f && fm::max(2.0f, NAN) == 2.0f && fm::min(-INFINITY, 0.0f) == -INFINITY);
    CHECK(fm::exp2(128.0f) == INFINITY && fm::exp2(-150.0f) == 0.0f && fm::exp2(-149.0f) == std::ldexp(1.0f, -149));
    CHECK(fm::exp2(0.0f) == 1.0f && fm::exp2(10.0f) == 1024.0f && fm::log2(1024.0f) == 10.0f && fm::log2(1.0f) == 0.0f);
    CHECK(fm::log2(0.0f) == -INFINITY && std::isnan(fm::log2(-1.0f)) && fm::log2(INFINITY) == INFINITY);
    CHECK(fm::log2(1e-45f) <= -149.0f && fm::pow(2.0f, 10.0f) == 1024.0f && fm::pow(0.0f, 2.0f) == 0.0f && fm::pow(5.0f, 0.0f) == 1.0f);
    CHECK(std::isnan(fm::sin(INFINITY)) && fm::sin(0.0f) == 0.0f && fm::cos(0.0f) == 1.0f);
}

// ---- single op runner (vertex stage, 4 lanes)
struct OpRun {
    float out[4][4];
    uint32_t outu[4][4];
};

static OpRun run_op(Op op, const uint32_t a[4][4], const uint32_t b[4][4], const uint32_t c[4][4], bool sat = false,
                    uint8_t sw0 = kSwzId, bool neg0 = false, bool abs0 = false) {
    Module m;
    m.stage = Stage::kVertex;
    const uint32_t i0 = m.input(Sem::kGeneric, 0), i1 = m.input(Sem::kGeneric, 1), i2 = m.input(Sem::kGeneric, 2);
    const uint32_t o = m.output(Sem::kGeneric, 0);
    Src s0 = isrc(i0, sw0);
    s0.neg = neg0, s0.abs = abs0;
    const uint8_t n = op_info(op).srcs;
    Inst& in = m.emit(op, odst(o), s0, n > 1 ? isrc(i1) : Src{}, n > 2 ? isrc(i2) : Src{});
    in.dst.sat = sat;
    const char* err = nullptr;
    if (!validate(m, &err)) printf("validate: %s\n", err);
    ip::Program* p = ip::create(m);
    ip::Machine mc;
    mc.bind(p);
    for (int k = 0; k < 4; ++k)
        for (int l = 0; l < 4; ++l) mc.in(0)->v[k][l] = a[k][l], mc.in(1)->v[k][l] = b[k][l], mc.in(2)->v[k][l] = c[k][l];
    mc.run(0xf, false);
    OpRun r;
    for (int k = 0; k < 4; ++k)
        for (int l = 0; l < 4; ++l) r.outu[k][l] = mc.out(0)->v[k][l], r.out[k][l] = bf(r.outu[k][l]);
    ip::destroy(p);
    return r;
}

static void fill(uint32_t d[4][4], std::initializer_list<uint32_t> v) {
    int i = 0;
    for (uint32_t x : v) d[i % 4][i / 4] = x, ++i; // component-major per lane: lane l gets 4 consecutive values
    for (; i < 16; ++i) d[i % 4][i / 4] = 0;
}
static void fillf(uint32_t d[4][4], std::initializer_list<float> v) {
    int i = 0;
    for (float x : v) d[i % 4][i / 4] = fb(x), ++i;
    for (; i < 16; ++i) d[i % 4][i / 4] = 0;
}

static void test_ops() {
    uint32_t a[4][4], b[4][4], c[4][4];
    fillf(a, {1, 2, 3, 4, -1, -2, 0.5f, 8, 0, 0, 0, 0, 1e30f, -1e30f, 3, 3});
    fillf(b, {2, 2, 2, 2, 4, 4, 4, 4, 1, 2, 3, 4, 1e30f, 1, 0, -0.0f});
    fillf(c, {1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1});
    OpRun r = run_op(Op::kMad, a, b, c);
    CHECK(r.out[0][0] == 3 && r.out[3][0] == 9 && r.out[1][1] == -7 && r.out[2][2] == 1);
    r = run_op(Op::kDp3, a, b, c);
    CHECK(r.out[0][0] == 12 && r.out[3][0] == 12 && r.out[0][1] == -10 && r.out[2][1] == -10);
    r = run_op(Op::kDp4, a, b, c);
    CHECK(r.out[1][0] == 20 && r.out[0][1] == 22);
    r = run_op(Op::kDp2, a, b, c);
    CHECK(r.out[3][0] == 6);
    r = run_op(Op::kAdd, a, b, c, true);
    CHECK(r.out[0][0] == 1 && r.out[0][1] == 1 && r.out[1][1] == 1 && r.out[0][3] == 1 && r.out[1][3] == 0);
    // neg/abs: abs first, then negate; swizzle .wzyx
    r = run_op(Op::kMov, a, b, c, false, swz(3, 2, 1, 0), true, true);
    CHECK(r.out[0][0] == -4 && r.out[3][0] == -1 && r.out[2][1] == -2 && r.out[0][1] == -8);
    r = run_op(Op::kMin, a, b, c);
    CHECK(r.out[0][1] == -1 && r.out[3][3] == -0.0f);
    fillf(a, {NAN, 1, -INFINITY, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0});
    fillf(b, {2, NAN, 5, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0});
    r = run_op(Op::kMax, a, b, c);
    CHECK(r.out[0][0] == 2 && r.out[1][0] == 1 && r.out[2][0] == 5);
    r = run_op(Op::kSlt, a, b, c);
    CHECK(r.outu[0][0] == 0 && r.outu[1][0] == 0 && r.outu[2][0] == ~0u);
    r = run_op(Op::kSne, a, b, c);
    CHECK(r.outu[0][0] == ~0u && r.outu[3][0] == 0);
    r = run_op(Op::kMov, a, b, c, true); // saturate NaN -> 0
    CHECK(r.outu[0][0] == 0 && r.out[1][0] == 1);
    fillf(a, {2.5f, -2.5f, 3.5f, -0.5f, 1.7f, -1.7f, 1e10f, -1e10f, NAN, 4e9f, -3e9f, 0.99f, 0, 0, 0, 0});
    r = run_op(Op::kRound, a, b, c);
    CHECK(r.out[0][0] == 2 && r.out[1][0] == -2 && r.out[2][0] == 4 && r.out[3][0] == 0 && std::signbit(r.out[3][0]));
    r = run_op(Op::kF2I, a, b, c);
    CHECK(int32_t(r.outu[0][0]) == 2 && int32_t(r.outu[1][1]) == -1 && int32_t(r.outu[2][1]) == INT32_MAX &&
          int32_t(r.outu[3][1]) == INT32_MIN && r.outu[0][2] == 0 && int32_t(r.outu[1][2]) == INT32_MAX &&
          int32_t(r.outu[2][2]) == INT32_MIN);
    r = run_op(Op::kF2U, a, b, c);
    CHECK(r.outu[1][0] == 0 && r.outu[0][0] == 2 && r.outu[1][2] == 4000000000u && r.outu[2][2] == 0 && r.outu[0][2] == 0 &&
          r.outu[2][1] == 0xffffffffu);
    r = run_op(Op::kFract, a, b, c);
    CHECK(r.out[0][0] == 0.5f && r.out[1][0] == 0.5f);
    r = run_op(Op::kSign, a, b, c);
    CHECK(r.out[0][0] == 1 && r.out[1][0] == -1 && r.out[0][2] == 0);
    // integer ops
    fill(a, {7, uint32_t(-7), 0x80000000u, 5, 1, 2, 3, 0xffffffffu, 100, 0, 0, 0, 0, 0, 0, 0});
    fill(b, {2, 2, uint32_t(-1), 0, 33, 31, 0, 1, 7, 0, 0, 0, 0, 0, 0, 0});
    r = run_op(Op::kIDiv, a, b, c);
    CHECK(int32_t(r.outu[0][0]) == 3 && int32_t(r.outu[1][0]) == -3 && r.outu[2][0] == 0x80000000u && r.outu[3][0] == 0);
    r = run_op(Op::kIMod, a, b, c);
    CHECK(int32_t(r.outu[0][0]) == 1 && int32_t(r.outu[1][0]) == -1 && r.outu[2][0] == 0 && r.outu[3][0] == 0);
    r = run_op(Op::kUDiv, a, b, c);
    CHECK(r.outu[0][0] == 3 && r.outu[1][0] == 0x7ffffffcu && r.outu[3][0] == 0 && r.outu[2][1] == 0 && r.outu[0][2] == 14);
    r = run_op(Op::kUMod, a, b, c);
    CHECK(r.outu[3][0] == 0 && r.outu[0][2] == 2);
    r = run_op(Op::kShl, a, b, c);
    CHECK(r.outu[0][1] == 2 && r.outu[1][1] == 0 && r.outu[2][1] == 3);
    r = run_op(Op::kIShr, a, b, c);
    CHECK(r.outu[2][0] == 0xffffffffu - 0 && int32_t(r.outu[1][0]) == -2 && r.outu[3][1] == 0xffffffffu);
    r = run_op(Op::kUShr, a, b, c);
    CHECK(r.outu[1][0] == 0x3ffffffeu && r.outu[3][1] == 0x7fffffffu);
    r = run_op(Op::kINeg, a, b, c);
    CHECK(r.outu[2][0] == 0x80000000u && int32_t(r.outu[0][0]) == -7);
    r = run_op(Op::kIAbs, a, b, c);
    CHECK(r.outu[1][0] == 7 && r.outu[2][0] == 0x80000000u);
    r = run_op(Op::kILt, a, b, c);
    CHECK(r.outu[1][0] == ~0u && r.outu[2][0] == ~0u && r.outu[0][0] == 0);
    r = run_op(Op::kULt, a, b, c);
    CHECK(r.outu[1][0] == 0 && r.outu[0][0] == 0 && r.outu[0][1] == ~0u);
    r = run_op(Op::kI2F, a, b, c);
    CHECK(r.out[1][0] == -7.0f && r.out[2][0] == -2147483648.0f);
    r = run_op(Op::kU2F, a, b, c);
    CHECK(r.out[2][0] == 2147483648.0f && r.out[3][1] == 4294967296.0f);
    fill(c, {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16});
    fill(a, {~0u, 0, 1, 0x80000000u, 0, 0, 0, 0, ~0u, ~0u, ~0u, ~0u, 0, 0, 0, 0});
    fill(b, {10, 20, 30, 40, 50, 60, 70, 80, 90, 100, 110, 120, 130, 140, 150, 160});
    r = run_op(Op::kSel, a, b, c);
    CHECK(r.outu[0][0] == 10 && r.outu[1][0] == 2 && r.outu[2][0] == 30 && r.outu[3][0] == 40 && r.outu[0][1] == 5 &&
          r.outu[0][2] == 90 && r.outu[0][3] == 13);
}

// ---- control flow, relative addressing, constants, kill, derivatives, budget
static void test_cf() {
    // Per-lane loop: out.x = sum of 1..in.x with continue on even, break when i > 6
    Module m;
    m.stage = Stage::kVertex;
    const uint32_t in = m.input(Sem::kGeneric, 0), out = m.output(Sem::kGeneric, 0);
    const uint32_t i = m.temp(), s = m.temp(), t = m.temp();
    const uint32_t k1 = m.imm_u(1, 1, 1, 1), k0 = m.imm_u(0, 0, 0, 0), k6 = m.imm_u(6, 6, 6, 6);
    m.emit(Op::kMov, rdst(i), msrc(k0));
    m.emit(Op::kMov, rdst(s), msrc(k0));
    m.emit(Op::kLoop);
    m.emit(Op::kIAdd, rdst(i), rsrc(i), msrc(k1));
    m.emit(Op::kIGe, rdst(t), isrc(in, swz_rep(0)), rsrc(i));
    m.emit(Op::kNot, rdst(t), rsrc(t));
    m.emit(Op::kIf, {}, rsrc(t));
    m.emit(Op::kBreak);
    m.emit(Op::kEndIf);
    m.emit(Op::kAnd, rdst(t), rsrc(i), msrc(k1));
    m.emit(Op::kIEq, rdst(t), rsrc(t), msrc(k0));
    m.emit(Op::kIf, {}, rsrc(t));
    m.emit(Op::kCont);
    m.emit(Op::kElse);
    m.emit(Op::kIAdd, rdst(s), rsrc(s), rsrc(i));
    m.emit(Op::kEndIf);
    m.emit(Op::kILt, rdst(t), msrc(k6), rsrc(i));
    m.emit(Op::kIf, {}, rsrc(t));
    m.emit(Op::kBreak);
    m.emit(Op::kEndIf);
    m.emit(Op::kEndLoop);
    m.emit(Op::kMov, odst(out), rsrc(s));
    const char* err = nullptr;
    CHECK(validate(m, &err));
    ip::Program* p = ip::create(m);
    ip::Machine mc;
    CHECK(p && mc.bind(p));
    const uint32_t n[4] = {0, 3, 10, 5};
    for (int l = 0; l < 4; ++l) mc.in(0)->v[0][l] = n[l];
    CHECK(mc.run(0xf, false) == 0xf);
    auto ref = [](uint32_t x) { uint32_t s = 0; for (uint32_t i = 1; i <= x; ++i) { if (!(i & 1)) continue; s += i; if (i > 6) break; } return s; };
    for (int l = 0; l < 4; ++l) CHECK(mc.out(0)->v[0][l] == ref(n[l]));
    // Inactive lanes must not be written: run only lanes 1 and 2
    for (int l = 0; l < 4; ++l) mc.in(0)->v[0][l] = 9;
    mc.run(0x6, false);
    CHECK(mc.out(0)->v[0][0] == 0 && mc.out(0)->v[0][1] == ref(9) && mc.out(0)->v[0][3] == 0);
    ip::destroy(p);

    // Ret inside if, relative addressing in and out of range, constant buffer beyond bound bytes
    Module r;
    r.stage = Stage::kVertex;
    const uint32_t ri = r.input(Sem::kGeneric, 0), ro = r.output(Sem::kGeneric, 0), ro2 = r.output(Sem::kGeneric, 1);
    const uint32_t a0 = r.temp(4), idx = r.temp(), tmp = r.temp();
    r.array(a0, 4);
    r.cbuf(0, 8);
    for (uint32_t e = 0; e < 4; ++e) r.emit(Op::kMov, rdst(a0 + e), msrc(r.imm_f(10.0f + e, 0, 0, 0)));
    r.emit(Op::kMov, rdst(idx), isrc(ri));
    Dst wd = rdst(a0, 0x1);
    wd.rel = idx, wd.rel_comp = 1; // write a0[in.y] = 99 (dropped when out of range)
    r.emit(Op::kMov, wd, msrc(r.imm_f(99, 99, 99, 99)));
    Src rs = rsrc(a0);
    rs.rel = idx, rs.rel_comp = 0;
    r.emit(Op::kMov, odst(ro, 0x1), rs);
    Src cs = csrc(0, 0);
    cs.rel = idx, cs.rel_comp = 2;
    r.emit(Op::kMov, odst(ro, 0x2), swizzled(cs, swz_rep(0)));
    r.emit(Op::kMov, rdst(tmp), rsrc(a0 + 3));
    r.emit(Op::kMov, odst(ro, 0x4), rsrc(tmp, swz_rep(0)));
    r.emit(Op::kINe, rdst(tmp), isrc(ri, swz_rep(3)), msrc(r.imm_u(0, 0, 0, 0)));
    r.emit(Op::kIf, {}, rsrc(tmp));
    r.emit(Op::kRet);
    r.emit(Op::kEndIf);
    r.emit(Op::kMov, odst(ro2), msrc(r.imm_f(1, 1, 1, 1)));
    CHECK(validate(r, &err));
    p = ip::create(r);
    CHECK(p && mc.bind(p));
    float cb[5] = {100, 0, 0, 0, 101}; // vec4 0 = 100, vec4 1 partially bound (x = 101), rest 0
    mc.set_cbuf(0, reinterpret_cast<const uint8_t*>(cb), sizeof cb);
    const int32_t rx[4] = {1, -1, 4, 3}, ry[4] = {3, 7, -100, 2}, rz[4] = {0, 1, 2, 9}, rw[4] = {0, 1, 0, 0};
    for (int l = 0; l < 4; ++l)
        mc.in(0)->v[0][l] = uint32_t(rx[l]), mc.in(0)->v[1][l] = uint32_t(ry[l]), mc.in(0)->v[2][l] = uint32_t(rz[l]),
        mc.in(0)->v[3][l] = uint32_t(rw[l]);
    CHECK(mc.run(0xf, false) == 0xf);
    const float ex[4] = {11, 0, 0, 13}, ey[4] = {100, 101, 0, 0}, ez[4] = {99, 13, 13, 13}, e2[4] = {1, 0, 1, 1};
    for (int l = 0; l < 4; ++l) {
        CHECK(bf(mc.out(0)->v[0][l]) == ex[l]);
        CHECK(bf(mc.out(0)->v[1][l]) == ey[l]);
        CHECK(bf(mc.out(0)->v[2][l]) == ez[l]);
        CHECK(bf(mc.out(1)->v[0][l]) == e2[l]);
    }
    ip::destroy(p);

    // Fragment: kill per lane, derivatives, and the instruction budget
    Module q;
    q.stage = Stage::kFragment;
    const uint32_t qi = q.input(Sem::kGeneric, 0), qo = q.output(Sem::kColor, 0);
    const uint32_t qt = q.temp();
    q.emit(Op::kMul, rdst(qt), isrc(qi), isrc(qi));
    q.emit(Op::kDdx, odst(qo, 0x1), rsrc(qt, swz_rep(0)));
    q.emit(Op::kDdy, odst(qo, 0x2), rsrc(qt, swz_rep(1)));
    q.emit(Op::kSlt, rdst(qt), isrc(qi, swz_rep(2)), msrc(q.imm_f(0, 0, 0, 0)));
    q.emit(Op::kKill, {}, rsrc(qt));
    q.emit(Op::kMov, odst(qo, 0x8), msrc(q.imm_f(1, 1, 1, 1)));
    CHECK(validate(q, &err));
    p = ip::create(q);
    CHECK(p && mc.bind(p) && ip::info(p).kills && ip::info(p).derivs);
    const float qx[4] = {1, 2, 1, 2}, qy[4] = {3, 3, 5, 5}, qz[4] = {1, -1, 1, 1};
    for (int l = 0; l < 4; ++l) mc.in(0)->v[0][l] = fb(qx[l]), mc.in(0)->v[1][l] = fb(qy[l]), mc.in(0)->v[2][l] = fb(qz[l]);
    CHECK(mc.run(0xf, true) == 0xd);
    CHECK(bf(mc.out(0)->v[0][0]) == 3 && bf(mc.out(0)->v[0][2]) == 3 && bf(mc.out(0)->v[1][0]) == 16 && bf(mc.out(0)->v[1][3]) == 16);
    CHECK(bf(mc.out(0)->v[3][0]) == 1 && bf(mc.out(0)->v[3][1]) == 0);
    ip::destroy(p);

    // Demote: the lane goes on for the derivatives of the others, does not store and does not complete
    Module h;
    h.stage = Stage::kFragment;
    h.sbuf(0, true);
    const uint32_t hi = h.input(Sem::kGeneric, 0), ho = h.output(Sem::kColor, 0), ht = h.temp();
    h.emit(Op::kSlt, rdst(ht), isrc(hi, swz_rep(2)), msrc(h.imm_f(0, 0, 0, 0)));
    h.emit(Op::kDemote, {}, rsrc(ht));
    h.emit(Op::kMul, rdst(ht), isrc(hi), isrc(hi));
    h.emit(Op::kDdx, odst(ho, 0x1), rsrc(ht, swz_rep(0)));
    h.emit(Op::kDdy, odst(ho, 0x2), rsrc(ht, swz_rep(1)));
    h.emit(Op::kStG, {File::kNone, 0x1}, msrc(h.imm_u(0, 0, 0, 0)), rsrc(ht)).unit = 0;
    CHECK(validate(h, &err));
    p = ip::create(h);
    CHECK(p && mc.bind(p) && ip::info(p).kills && ip::info(p).stores);
    static uint32_t stored;
    stored = 0;
    mc.set_mem([](void*, const ip::MemReq& r) { if (r.op == Op::kStG) stored |= r.lanes; }, nullptr);
    for (int l = 0; l < 4; ++l) mc.in(0)->v[0][l] = fb(qx[l]), mc.in(0)->v[1][l] = fb(qy[l]), mc.in(0)->v[2][l] = fb(qz[l]);
    CHECK(mc.run(0xf, true) == 0xd && stored == 0xd);
    CHECK(bf(mc.out(0)->v[0][0]) == 3 && bf(mc.out(0)->v[0][2]) == 3 && bf(mc.out(0)->v[1][0]) == 16 && bf(mc.out(0)->v[1][3]) == 16);
    mc.set_mem(nullptr, nullptr);
    ip::destroy(p);

    // Budget: lanes 0/1 loop forever, lanes 2/3 finish immediately
    Module b;
    b.stage = Stage::kFragment;
    const uint32_t bi = b.input(Sem::kGeneric, 0), bo = b.output(Sem::kColor, 0), bt = b.temp();
    b.emit(Op::kMov, odst(bo), msrc(b.imm_f(1, 1, 1, 1)));
    b.emit(Op::kIf, {}, isrc(bi, swz_rep(0)));
    b.emit(Op::kLoop);
    b.emit(Op::kAdd, rdst(bt), rsrc(bt), msrc(b.imm_f(1, 1, 1, 1)));
    b.emit(Op::kEndLoop);
    b.emit(Op::kEndIf);
    CHECK(validate(b, &err));
    p = ip::create(b);
    mc.bind(p);
    for (int l = 0; l < 4; ++l) mc.in(0)->v[0][l] = l < 2 ? 1 : 0;
    const auto t0 = std::chrono::steady_clock::now();
    const uint32_t done = mc.run(0xf, true);
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    printf("budget: completed lanes 0x%x, executed %u (budget %u) in %.1f ms\n", done, mc.executed(), ip::kBudget, ms);
    CHECK(done == 0xc && mc.executed() > ip::kBudget && mc.executed() <= ip::kBudget + b.code.size());
    ip::destroy(p);
}

// ---- random structurally valid modules: never crash, never run past the budget
static uint32_t tex_calls;
static void fuzz_tex(void*, const ip::TexReq& q) {
    ++tex_calls;
    for (int k = 0; k < 4; ++k)
        for (int l = 0; l < 4; ++l) q.dst->v[k][l] = q.src[0]->v[k][l] ^ q.src[1]->v[(k + 1) & 3][l];
}

static void fuzz(int iters, uint32_t seed) {
    std::mt19937 rng(seed);
    auto rnd = [&](uint32_t n) { return uint32_t(rng() % n); };
    size_t valid = 0, budget_hits = 0, compared = 0;
    uint64_t total = 0;
    for (int it = 0; it < iters; ++it) {
        Module m;
        m.stage = rnd(2) ? Stage::kFragment : Stage::kVertex;
        const uint32_t ntemp = 4 + rnd(12);
        m.temp(ntemp);
        const uint32_t nin = 1 + rnd(3), nout = 1 + rnd(3);
        for (uint32_t i = 0; i < nin; ++i) m.input(Sem::kGeneric, uint8_t(i));
        for (uint32_t i = 0; i < nout; ++i) m.output(m.stage == Stage::kFragment ? Sem::kColor : Sem::kGeneric, uint8_t(i));
        m.cbuf(0, 1 + rnd(4));
        m.array(rnd(2), 2 + rnd(3));
        for (int i = 0; i < 4; ++i) m.imm_u(rng(), rng() & 0xff, uint32_t(int32_t(rnd(9)) - 4), fb(float(rnd(5))));
        m.sampler(0, TexTarget::k2D);
        auto src = [&]() {
            Src s;
            switch (rnd(5)) {
            case 0: s = isrc(rnd(nin)); break;
            case 1: s = msrc(rnd(uint32_t(m.imm.size() / 4))); break;
            case 2: s = csrc(0, rnd(m.cbufs[0].vec4s)); if (rnd(3) == 0) s.rel = rnd(ntemp), s.rel_comp = uint8_t(rnd(4)); break;
            default: s = rsrc(rnd(ntemp)); break;
            }
            if (s.file == File::kTemp && rnd(4) == 0) {
                s.index = m.arrays[0].first + rnd(m.arrays[0].len);
                s.rel = rnd(ntemp), s.rel_comp = uint8_t(rnd(4));
            }
            s.swizzle = uint8_t(rng());
            s.neg = rnd(4) == 0, s.abs = rnd(5) == 0;
            return s;
        };
        auto dst = [&]() {
            Dst d = rnd(4) == 0 ? odst(rnd(nout)) : rdst(rnd(ntemp));
            d.mask = uint8_t(1 + rnd(15));
            d.sat = rnd(6) == 0;
            if (d.file == File::kTemp && rnd(5) == 0) d.index = m.arrays[0].first + rnd(m.arrays[0].len), d.rel = rnd(ntemp), d.rel_comp = uint8_t(rnd(4));
            return d;
        };
        std::vector<int> cf; // 1 if, 2 else, 3 loop
        int loops = 0;
        const uint32_t len = 4 + rnd(60);
        for (uint32_t k = 0; k < len; ++k) {
            const uint32_t pick = rnd(100);
            if (pick < 8 && cf.size() < 6) { m.emit(Op::kIf, {}, src()); cf.push_back(1); continue; }
            if (pick < 12 && !cf.empty() && cf.back() == 1) { m.emit(Op::kElse); cf.back() = 2; continue; }
            if (pick < 18 && !cf.empty() && cf.back() != 3) { m.emit(Op::kEndIf); cf.pop_back(); continue; }
            if (pick < 22 && cf.size() < 6) { m.emit(Op::kLoop); cf.push_back(3); ++loops; continue; }
            if (pick < 27 && !cf.empty() && cf.back() == 3) { m.emit(Op::kEndLoop); cf.pop_back(); --loops; continue; }
            if (pick < 31 && loops) { m.emit(rnd(2) ? Op::kBreak : Op::kCont); continue; }
            if (pick < 33) { m.emit(Op::kRet); continue; }
            if (pick < 36 && m.stage == Stage::kFragment) { m.emit(Op::kKill, {}, rnd(3) ? src() : Src{}); continue; }
            if (pick < 40) {
                const Op tops[] = {Op::kTex, Op::kTxb, Op::kTxl, Op::kTxd, Op::kTxf, Op::kTxs, Op::kTxp};
                const Op op = tops[rnd(7)];
                Inst& in = m.emit(op, dst(), src(), op_info(op).srcs > 1 ? src() : Src{}, op_info(op).srcs > 2 ? src() : Src{});
                in.unit = 0, in.target = TexTarget::k2D;
                continue;
            }
            Op op;
            do op = Op(rnd(uint32_t(Op::kCount)));
            while (op_info(op).cls == OpClass::kCtl || op_info(op).cls == OpClass::kTex || op_info(op).cls == OpClass::kMem ||
                   (m.stage != Stage::kFragment && (op == Op::kDdx || op == Op::kDdy || is_interp(op))));
            const uint8_t ns = op_info(op).srcs;
            if (is_interp(op)) { m.emit(op, dst(), isrc(rnd(nin)), ns > 1 ? src() : Src{}); continue; }
            Inst& in = m.emit(op, dst(), ns > 0 ? src() : Src{}, ns > 1 ? src() : Src{}, ns > 2 ? src() : Src{});
            if (!is_double(op)) continue;
            in.dst.mask = uint8_t(1 + in.dst.mask % 3), in.dst.sat = in.dst.sat && double_result(op);
            for (Src& s : in.src) {
                if (double_sources(op)) s.swizzle &= 0xf5;
                else s.neg = s.abs = false;
            }
        }
        while (!cf.empty()) { m.emit(cf.back() == 3 ? Op::kEndLoop : Op::kEndIf); cf.pop_back(); }
        if (!validate(m)) continue;
        ++valid;
        ip::Program* p = ip::create(m);
        CHECK(p);
        if (!p) continue;
        ip::Machine mc;
        mc.bind(p);
        mc.set_tex(fuzz_tex, nullptr);
        uint32_t cbd[16];
        for (uint32_t& x : cbd) x = rng();
        mc.set_cbuf(0, reinterpret_cast<const uint8_t*>(cbd), rnd(80));
        for (uint32_t i = 0; i < nin; ++i)
            for (int k = 0; k < 4; ++k)
                for (int l = 0; l < 4; ++l) mc.in(i)->v[k][l] = rnd(3) ? rng() % 16 : rng();
        mc.run(1 + rnd(15), m.stage == Stage::kFragment);
        CHECK(mc.executed() <= ip::kBudget + m.code.size());
        budget_hits += mc.executed() > ip::kBudget;
        total += mc.executed();
        // All groups at once give each lane what it gets alone, where no instruction looks at other lanes
        bool votes = false;
        for (const Inst& i : m.code) votes |= i.op == Op::kVoteAny;
        if (!ip::info(p).derivs && !votes && mc.executed() <= ip::kBudget) {
            uint32_t in[3][4][ip::kRunLanes];
            for (auto& i : in)
                for (auto& k : i)
                    for (uint32_t& l : k) l = rnd(3) ? rng() % 16 : rng();
            const bool quad = m.stage == Stage::kFragment;
            auto go = [&](ip::Machine& x, uint32_t lanes) {
                x.bind(p), x.set_tex(fuzz_tex, nullptr), x.set_cbuf(0, reinterpret_cast<const uint8_t*>(cbd), sizeof(cbd));
                for (uint32_t i = 0; i < nin; ++i)
                    for (uint32_t k = 0; k < 4; ++k)
                        for (uint32_t l = 0; l < ip::kRunLanes; ++l) x.in(i, 0, l / 4)->v[k][l % 4] = in[i][k][l];
                return x.run(lanes, quad);
            };
            ip::Machine all, one;
            const uint32_t live = go(all, (1u << ip::kRunLanes) - 1);
            bool same = true;
            for (uint32_t l = 0; l < ip::kRunLanes && all.executed() <= ip::kBudget; ++l) {
                const uint32_t lv = go(one, 1u << l);
                same &= (lv >> l & 1) == (live >> l & 1);
                for (uint32_t o = 0; o < nout && (lv >> l & 1); ++o)
                    for (uint32_t k = 0; k < 4; ++k) same &= all.out(o, l / 4)->v[k][l % 4] == one.out(o, l / 4)->v[k][l % 4];
            }
            compared += all.executed() <= ip::kBudget;
            if (!same) printf("seed %u, program %d: lanes differ\n", seed, it);
            CHECK(same);
        }
        ip::destroy(p);
    }
    printf("fuzz: %zu valid modules of %d, %zu hit the budget, %llu instructions, %u tex calls\n", valid, iters,
           budget_hits, (unsigned long long)total, tex_calls);
    printf("fuzz: %zu compared lane by lane\n", compared);
    CHECK(valid > size_t(iters) / 2 && compared > valid / 4);
}

// ---- interpreter throughput: typical vertex transform (4 DP4 + varyings)
static void bench() {
    Module m;
    m.stage = Stage::kVertex;
    const uint32_t pos = m.input(Sem::kGeneric, 0), col = m.input(Sem::kGeneric, 1);
    const uint32_t op = m.output(Sem::kPosition), oc = m.output(Sem::kColor);
    m.cbuf(0, 4);
    for (uint32_t r = 0; r < 4; ++r) m.emit(Op::kDp4, odst(op, uint8_t(1u << r)), csrc(0, r), isrc(pos));
    const uint32_t t = m.temp();
    m.emit(Op::kMad, rdst(t), isrc(col), msrc(m.imm_f(0.5f, 0.5f, 0.5f, 1)), msrc(m.imm_f(0.25f, 0, 0, 0)));
    m.emit(Op::kMul, odst(oc), rsrc(t), rsrc(t));
    ip::Program* p = ip::create(m);
    ip::Machine mc;
    mc.bind(p);
    const int n = 2000000;
    const auto t0 = std::chrono::steady_clock::now();
    uint32_t acc = 0;
    for (int i = 0; i < n; ++i) {
        mc.in(0)->v[0][0] = fb(float(i));
        acc += mc.run(0xf, false);
    }
    const double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    printf("interp bench: %.1f M groups/s, %.1f M vertices/s, %.0f M instr/s (acc %u)\n", n / s / 1e6, 4 * n / s / 1e6,
           6.0 * n / s / 1e6, acc & 1);
    ip::destroy(p);
}

int main(int argc, char** argv) {
    const int iters = argc > 1 ? atoi(argv[1]) : 20000;
    test_fmath();
    test_ops();
    test_cf();
    fuzz(iters, 12345);
    bench();
    printf(fails ? "INTERP TEST FAILED (%d of %d)\n" : "INTERP TEST PASS (%d checks)\n", fails ? fails : checks, checks);
    return fails != 0;
}
