// Host test of the Vivante GC shader instruction simulator with hand-assembled instructions
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/vivante-gc/test/gc_sim.h"
#include <cmath>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <vector>

using namespace gcsim;

namespace {

uint32_t g_checks = 0, g_fails = 0;
bool g_verbose = false;

void check(bool ok, const char* what, uint64_t a = 0, uint64_t b = 0) {
    ++g_checks;
    if (ok) return;
    if (++g_fails < 60) std::printf("FAIL %s (0x%llx 0x%llx)\n", what, (unsigned long long)a, (unsigned long long)b);
}

void checkf(float got, float want, const char* what, float tol = 0.0f) {
    bool ok = std::isnan(want) ? std::isnan(got) : std::fabs(got - want) <= tol;
    ++g_checks;
    if (ok) return;
    if (++g_fails < 60) std::printf("FAIL %s (got %g want %g)\n", what, double(got), double(want));
}

// Bit positions from etnaviv.xml; a field setter, not an encoder
struct I {
    uint32_t w[4] = {};
    I& set(unsigned lo, unsigned hi, uint32_t v) {
        for (unsigned b = lo; b <= hi; ++b) {
            uint32_t bit = (v >> (b - lo)) & 1;
            w[b / 32] = (w[b / 32] & ~(1u << (b % 32))) | bit << (b % 32);
        }
        return *this;
    }
};

constexpr unsigned kUse[3] = {43, 70, 99}, kReg[3] = {44, 71, 100}, kSwz[3] = {54, 81, 110};
constexpr unsigned kNeg[3] = {62, 89, 118}, kAbs[3] = {63, 90, 119}, kAm[3] = {64, 91, 121}, kRg[3] = {67, 96, 124};

enum : uint32_t {
    NOP = 0x00, ADD = 0x01, MAD = 0x02, MUL = 0x03, DP3 = 0x05, DP4 = 0x06, DSX = 0x07, DSY = 0x08,
    MOV = 0x09, MOVAR = 0x0a, RCP = 0x0c, RSQ = 0x0d, SELECT = 0x0f, SET = 0x10, EXP = 0x11, LOG = 0x12,
    FRC = 0x13, CALL = 0x14, RET = 0x15, BRANCH = 0x16, TEXKILL = 0x17, TEXLD = 0x18, TEXLDB = 0x19,
    SQRT = 0x21, SIN = 0x22, COS = 0x23, FLOOR = 0x25, CEIL = 0x26, SIGN = 0x27, I2F = 0x2d, F2I = 0x2e,
    CMP = 0x31, LOAD = 0x32, STORE = 0x33, ATOM_ADD = 0x65, ATOM_CMPXCHG = 0x67, ATOM_MIN = 0x68, IMULLO0 = 0x3c, TXF = 0x49, MOVAI = 0x56, IABS = 0x57, LEADZERO = 0x58, LSHIFT = 0x59,
    RSHIFT = 0x5a, OR = 0x5c, AND = 0x5d, XOR = 0x5e, NOT = 0x5f, POPCOUNT = 0x61, DIV = 0x64,
    BITREV = 0x6d, DP2 = 0x73
};
enum : uint32_t { F32 = 0, S32 = 1, S8 = 2, U16 = 3, S16 = 5, U32 = 6, U8 = 7 };
enum : uint32_t { GT = 1, LT = 2, GE = 3, LE = 4, EQ = 5, NE = 6, NOTC = 10, NZ = 11, GZ = 13, LZ = 15 };
enum : uint32_t { XYZW = 0xe4, XXXX = 0x00, YYYY = 0x55, ZZZZ = 0xaa, WWWW = 0xff, WZYX = 0x1b, YZWX = 0x39, ZYYY = 0x56 };
constexpr uint32_t swz(uint32_t x, uint32_t y, uint32_t z, uint32_t w) { return x | y << 2 | z << 4 | w << 6; }

struct S {
    uint32_t rgroup = 0, reg = 0, swiz = XYZW;
    bool neg = false, abs = false;
    uint32_t amode = 0;
};
S T(uint32_t r, uint32_t s = XYZW) { return {0, r, s}; }
S U(uint32_t r, uint32_t s = XYZW) { return {2, r, s}; }
S neg(S s) { s.neg = true; return s; }
S absv(S s) { s.abs = true; return s; }
S rel(S s, uint32_t am) { s.amode = am; return s; }

I& op(I& i, uint32_t opc) { return i.set(0, 5, opc & 63).set(80, 80, opc >> 6); }
I& dst(I& i, uint32_t reg, uint32_t mask = 15, uint32_t amode = 0) {
    return i.set(12, 12, 1).set(13, 15, amode).set(16, 22, reg).set(23, 26, mask);
}
I& src(I& i, unsigned k, const S& s) {
    return i.set(kUse[k], kUse[k], 1).set(kReg[k], kReg[k] + 8, s.reg).set(kSwz[k], kSwz[k] + 7, s.swiz)
        .set(kNeg[k], kNeg[k], s.neg).set(kAbs[k], kAbs[k], s.abs).set(kAm[k], kAm[k] + 2, s.amode)
        .set(kRg[k], kRg[k] + 2, s.rgroup);
}
// rgroup 7: 20-bit payload spread over REG, SWIZ, NEG, ABS and AMODE bit 0; AMODE 2:1 is the type
I& imm(I& i, unsigned k, uint32_t itype, uint32_t raw) {
    S s{7, raw & 0x1ff, (raw >> 9) & 0xff, bool((raw >> 17) & 1), bool((raw >> 18) & 1), itype << 1 | ((raw >> 19) & 1)};
    return src(i, k, s);
}
I& type(I& i, uint32_t t) { return i.set(53, 53, t >> 2).set(94, 95, t & 3); }
I& cond(I& i, uint32_t c) { return i.set(6, 10, c); }
I& sat(I& i) { return i.set(11, 11, 1); }
I& target(I& i, uint32_t t) { return i.set(103, 117, t); }
// temporaries: the same setters on a copy
I imm(I&& i, unsigned k, uint32_t itype, uint32_t raw) { return imm(i, k, itype, raw); }
I cond(I&& i, uint32_t c) { return cond(i, c); }
I sat(I&& i) { return sat(i); }

uint32_t f20(float f) {
    uint32_t u;
    std::memcpy(&u, &f, 4);
    return u >> 12;
}
uint32_t fu(float f) {
    uint32_t u;
    std::memcpy(&u, &f, 4);
    return u;
}
float uf(uint32_t u) {
    float f;
    std::memcpy(&f, &u, 4);
    return f;
}

I alu(uint32_t opc, uint32_t d, uint32_t mask, std::initializer_list<std::pair<unsigned, S>> srcs, uint32_t t = F32) {
    I i;
    op(i, opc);
    dst(i, d, mask);
    for (auto& [k, s] : srcs) src(i, k, s);
    type(i, t);
    return i;
}
I branch(uint32_t tgt) {
    I i;
    op(i, BRANCH);
    target(i, tgt);
    return i;
}

struct Prog {
    std::vector<I> v;
    Prog& operator<<(const I& i) {
        v.push_back(i);
        return *this;
    }
    std::vector<uint32_t> words() const {
        std::vector<uint32_t> w;
        for (auto& i : v) w.insert(w.end(), i.w, i.w + 4);
        return w;
    }
};

Machine machine(Config cfg = {}) {
    Machine m;
    m.cfg = cfg;
    m.uniforms.assign(size_t(cfg.uniforms) * 4, 0);
    m.reset();
    return m;
}
void uni(Machine& m, uint32_t idx, float x, float y, float z, float w) {
    float v[4] = {x, y, z, w};
    for (int c = 0; c < 4; ++c) m.uniforms[idx * 4 + c] = fu(v[c]);
}
void setf(Machine& m, uint32_t t, float x, float y, float z, float w) {
    float v[4] = {x, y, z, w};
    for (uint32_t l = 0; l < kLanes; ++l)
        for (uint32_t c = 0; c < 4; ++c) m.reg(t, c, l) = fu(v[c]);
}
void seti(Machine& m, uint32_t t, uint32_t x, uint32_t y, uint32_t z, uint32_t w) {
    uint32_t v[4] = {x, y, z, w};
    for (uint32_t l = 0; l < kLanes; ++l)
        for (uint32_t c = 0; c < 4; ++c) m.reg(t, c, l) = v[c];
}
float rf(Machine& m, uint32_t t, uint32_t c, uint32_t l = 0) { return uf(m.reg(t, c, l)); }

bool run(Machine& m, const Prog& p, uint32_t lanes = 0xf, uint64_t budget = 1u << 20) {
    auto w = p.words();
    bool ok = m.run(w.data(), uint32_t(p.v.size()), lanes, budget);
    if (g_verbose)
        for (auto& e : m.errors) std::printf("  sim: %s\n", e.c_str());
    return ok;
}

// expects a decode or runtime error that mentions `what`
void expect_error(Machine& m, const Prog& p, const char* what, const char* name) {
    m.errors.clear();
    bool ok = run(m, p);
    bool found = false;
    for (auto& e : m.errors) found |= e.find(what) != std::string::npos;
    check(!ok && found, name);
    if (!found && !m.errors.empty()) std::printf("  (%s: first error: %s)\n", name, m.errors[0].c_str());
}
void expect_ok(Machine& m, const Prog& p, const char* name) {
    m.errors.clear();
    bool ok = run(m, p);
    check(ok && m.errors.empty(), name);
    if (!ok && !m.errors.empty()) std::printf("  (%s: %s)\n", name, m.errors[0].c_str());
}

void test_float_alu() {
    Machine m = machine();
    uni(m, 0, 1, 2, 3, 4);
    uni(m, 1, 0.5f, -1, 8, -2);
    uni(m, 2, 1.25f, -1.25f, 3, -0.5f);
    setf(m, 4, 77, 77, 77, 77);
    Prog p;
    p << alu(MOV, 1, 15, {{2, U(0)}})
      << alu(ADD, 2, 15, {{0, T(1)}, {2, U(1)}})
      << alu(MUL, 3, 15, {{0, T(1, WZYX)}, {1, neg(absv(U(1)))}})
      << alu(MAD, 4, 5, {{0, T(1)}, {1, T(1)}, {2, U(1)}})
      << alu(DP3, 5, 15, {{0, T(1)}, {1, U(1)}})
      << alu(DP4, 6, 10, {{0, T(1)}, {1, U(1)}})
      << sat(alu(MOV, 7, 15, {{2, U(1)}}))
      << alu(FRC, 8, 15, {{2, U(2)}})
      << alu(FLOOR, 9, 15, {{2, U(2)}})
      << alu(CEIL, 10, 15, {{2, U(2)}})
      << alu(SIGN, 11, 15, {{2, U(2)}})
      << alu(MOV, 12, 15, {{2, neg(U(1, swz(1, 1, 3, 0)))}});
    expect_ok(m, p, "float alu runs");
    for (uint32_t l = 0; l < kLanes; ++l) {
        checkf(rf(m, 1, 2, l), 3, "mov");
        checkf(rf(m, 2, 0, l), 1.5f, "add x");
        checkf(rf(m, 2, 3, l), 2, "add w");
    }
    checkf(rf(m, 3, 0), -2, "mul swizzle neg abs x");
    checkf(rf(m, 3, 1), -3, "mul swizzle neg abs y");
    checkf(rf(m, 3, 2), -16, "mul swizzle neg abs z");
    checkf(rf(m, 3, 3), -2, "mul swizzle neg abs w");
    checkf(rf(m, 4, 0), 1.5f, "mad x");
    checkf(rf(m, 4, 1), 77, "mad mask y");
    checkf(rf(m, 4, 2), 17, "mad z");
    checkf(rf(m, 4, 3), 77, "mad mask w");
    for (int c = 0; c < 4; ++c) checkf(rf(m, 5, c), 22.5f, "dp3 replicated");
    checkf(rf(m, 6, 1), 14.5f, "dp4 y");
    checkf(rf(m, 6, 3), 14.5f, "dp4 w");
    checkf(rf(m, 6, 0), 0, "dp4 mask x");
    float sat_w[4] = {0.5f, 0, 1, 0}, frc_w[4] = {0.25f, 0.75f, 0, 0.5f}, fl_w[4] = {1, -2, 3, -1};
    float ce_w[4] = {2, -1, 3, -0.0f}, sg_w[4] = {1, -1, 1, -1}, ng_w[4] = {1, 1, 2, -0.5f};
    for (int c = 0; c < 4; ++c) {
        checkf(rf(m, 7, c), sat_w[c], "sat");
        checkf(rf(m, 8, c), frc_w[c], "frc");
        checkf(rf(m, 9, c), fl_w[c], "floor");
        checkf(rf(m, 10, c), ce_w[c], "ceil");
        checkf(rf(m, 11, c), sg_w[c], "sign");
        checkf(rf(m, 12, c), ng_w[c], "mov swizzle neg");
    }
    check(m.executed == 12 * 4, "executed count", m.executed);
}

void test_scalar() {
    Machine m = machine();
    uni(m, 0, 4, 0.25f, 2, 8);
    uni(m, 1, 1, 2, 0.5f, 0);
    Prog p;
    p << alu(RCP, 1, 15, {{2, U(0, swz(1, 0, 2, 3))}})
      << alu(RSQ, 2, 15, {{2, U(0)}})
      << alu(EXP, 3, 3, {{2, U(0, ZZZZ)}})
      << alu(LOG, 4, 15, {{2, U(0, WWWW)}})
      << alu(SQRT, 5, 15, {{2, U(0)}})
      << alu(SIN, 6, 15, {{2, U(1)}})
      << alu(COS, 7, 15, {{2, U(1, YYYY)}})
      << alu(SIN, 8, 15, {{2, U(1, ZZZZ)}});
    expect_ok(m, p, "scalar ops run");
    for (int c = 0; c < 4; ++c) {
        checkf(rf(m, 1, c), 4, "rcp of swizzled x");
        checkf(rf(m, 2, c), 0.5f, "rsq");
        checkf(rf(m, 4, c), 3, "log2");
        checkf(rf(m, 5, c), 2, "sqrt");
        checkf(rf(m, 6, c), 1, "sin(x*pi/2)", 1e-6f);
        checkf(rf(m, 7, c), -1, "cos(x*pi/2)", 1e-6f);
        checkf(rf(m, 8, c), std::sqrt(0.5f), "sin(0.5*pi/2)", 1e-6f);
    }
    checkf(rf(m, 3, 0), 4, "exp2 x");
    checkf(rf(m, 3, 1), 4, "exp2 y");
    checkf(rf(m, 3, 2), 0, "exp2 mask z");

    Config c;
    c.sqrt_trig = false;
    Machine m2 = machine(c);
    Prog p2;
    p2 << alu(SQRT, 1, 15, {{2, U(0)}});
    expect_error(m2, p2, "SQRT_TRIG", "sqrt needs feature");
    c = {};
    c.sign_floor_ceil = false;
    Machine m3 = machine(c);
    Prog p3;
    p3 << alu(FLOOR, 1, 15, {{2, U(0)}});
    expect_error(m3, p3, "SIGN_FLOOR_CEIL", "floor needs feature");
}

void test_select_cmp_set() {
    Config c;
    c.halti = 2;
    Machine m = machine(c);
    setf(m, 1, 1, 5, -3, 2);
    setf(m, 2, 2, 5, -4, 2);
    setf(m, 9, 0, 1, 0, 1);
    Prog p;
    p << cond(alu(SELECT, 3, 15, {{0, T(1)}, {1, T(2)}, {2, T(1)}}), GT)
      << cond(alu(SELECT, 4, 15, {{0, T(1)}, {1, T(2)}, {2, T(1)}}), LT)
      << cond(alu(SET, 5, 15, {{0, T(1)}, {1, T(2)}}), EQ)
      << cond(alu(SET, 6, 15, {{0, T(1)}, {1, T(2)}}), GE)
      << imm(cond(alu(CMP, 7, 15, {{0, T(1)}, {1, T(2)}}), LT), 2, 1, 0xfffff)
      << cond(alu(SELECT, 8, 15, {{0, T(9)}, {1, T(1)}, {2, T(2)}}), NZ)
      << cond(alu(SET, 10, 15, {{0, T(2)}, {1, T(2)}}), LZ)
      << cond(alu(SET, 11, 15, {{0, T(1)}, {1, T(2)}}), NE);
    expect_ok(m, p, "select/cmp/set run");
    float mn[4] = {1, 5, -4, 2}, mx[4] = {2, 5, -3, 2}, eq[4] = {0, 1, 0, 1}, ge[4] = {0, 1, 1, 1};
    float cs[4] = {2, 5, -4, 2}, lz[4] = {0, 0, 1, 0}, ne[4] = {1, 0, 1, 0};
    uint32_t lt[4] = {0xffffffff, 0, 0, 0};
    for (int k = 0; k < 4; ++k) {
        checkf(rf(m, 3, k), mn[k], "select.gt is fmin");
        checkf(rf(m, 4, k), mx[k], "select.lt is fmax");
        checkf(rf(m, 5, k), eq[k], "set.eq");
        checkf(rf(m, 6, k), ge[k], "set.ge");
        check(m.reg(7, k, 0) == lt[k], "cmp.lt gives src2 or 0", m.reg(7, k, 0));
        checkf(rf(m, 8, k), cs[k], "select.nz is csel");
        checkf(rf(m, 10, k), lz[k], "set.lz unary");
        checkf(rf(m, 11, k), ne[k], "set.ne");
    }
    // integer compares follow TYPE
    seti(m, 12, 0xffffffff, 1, 0x80000000, 7);
    seti(m, 13, 0, 2, 0x7fffffff, 7);
    Prog q;
    q << imm(cond(alu(CMP, 14, 15, {{0, T(12)}, {1, T(13)}}, S32), LT), 2, 1, 0xfffff)
      << imm(cond(alu(CMP, 15, 15, {{0, T(12)}, {1, T(13)}}, U32), LT), 2, 1, 0xfffff)
      << cond(alu(SELECT, 16, 15, {{0, T(12)}, {1, T(13)}, {2, T(12)}}, U32), GT)
      << cond(alu(SET, 17, 15, {{0, T(12)}, {1, T(13)}}, S32), LE);
    expect_ok(m, q, "integer compares run");
    uint32_t s_lt[4] = {~0u, ~0u, ~0u, 0}, u_lt[4] = {0, ~0u, 0, 0}, umin[4] = {0, 1, 0x7fffffff, 7};
    float s_le[4] = {1, 1, 1, 1};
    for (int k = 0; k < 4; ++k) {
        check(m.reg(14, k, 0) == s_lt[k], "cmp.lt.s32", m.reg(14, k, 0));
        check(m.reg(15, k, 0) == u_lt[k], "cmp.lt.u32", m.reg(15, k, 0));
        check(m.reg(16, k, 0) == umin[k], "select.gt.u32 is umin", m.reg(16, k, 0));
        checkf(rf(m, 17, k), s_le[k], "set.le.s32");
    }
}

void test_immediates() {
    Config c;
    c.halti = 2;
    Machine m = machine(c);
    uni(m, 0, 1, 2, 3, 4);
    Prog p;
    p << imm(alu(MOV, 1, 1, {}), 2, 0, f20(1.0f))
      << imm(alu(MOV, 1, 2, {}), 2, 0, f20(-2.5f))
      << imm(alu(MOV, 1, 4, {}), 2, 1, uint32_t(-5) & 0xfffff)
      << imm(alu(MOV, 1, 8, {}), 2, 2, 0x12345)
      << imm(alu(MOV, 2, 1, {}), 2, 3, 0x3c00)
      << imm(alu(MOV, 2, 2, {}), 2, 3, 0xc000)
      << imm(alu(MOV, 2, 4, {}), 2, 2, 0xfffff)
      << imm(alu(ADD, 3, 15, {{0, U(0)}}), 2, 0, f20(1.0f))
      << imm(alu(ADD, 4, 15, {{0, U(0)}}), 2, 0, f20(-1.0f));
    expect_ok(m, p, "immediates run");
    checkf(rf(m, 1, 0), 1.0f, "f20 1.0");
    checkf(rf(m, 1, 1), -2.5f, "f20 -2.5 (sign in AMODE bit 0)");
    check(m.reg(1, 2, 0) == 0xfffffffb, "s20 -5", m.reg(1, 2, 0));
    check(m.reg(1, 3, 0) == 0x12345, "u20", m.reg(1, 3, 0));
    checkf(rf(m, 2, 0), 1.0f, "f16 1.0");
    checkf(rf(m, 2, 1), -2.0f, "f16 -2.0");
    check(m.reg(2, 2, 0) == 0xfffff, "u20 max", m.reg(2, 2, 0));
    for (int k = 0; k < 4; ++k) {
        checkf(rf(m, 3, k), float(k + 2), "immediate replicated to all components");
        checkf(rf(m, 4, k), float(k), "negative f20 immediate");
    }
    Machine m0 = machine();
    Prog q;
    q << imm(alu(MOV, 1, 15, {}), 2, 0, f20(1.0f));
    expect_error(m0, q, "HALTI2", "immediates below HALTI2");
    Prog r;
    r << imm(alu(MOV, 1, 15, {}), 2, 3, 0x13c00);
    expect_error(m, r, "f16 immediate", "f16 immediate upper bits");
}

void test_integer() {
    Config c;
    c.halti = 2;
    Machine m = machine(c);
    seti(m, 1, 5, uint32_t(-7), 0x7fffffff, 0x80000000);
    seti(m, 2, 3, 2, 1, 31);
    setf(m, 18, 2.7f, -2.7f, 3e9f, NAN);
    setf(m, 30, 300.0f, -300.0f, 70000.0f, -1.0f);
    Prog p;
    p << alu(ADD, 3, 15, {{0, T(1)}, {2, T(2)}}, S32)
      << imm(alu(ADD, 4, 15, {{2, neg(T(1))}}, S32), 0, 1, 0)
      << alu(IMULLO0, 5, 15, {{0, T(1, YYYY)}, {1, T(2, XXXX)}}, S32)
      << alu(AND, 6, 15, {{0, T(1)}, {2, T(2)}}, U32)
      << alu(OR, 7, 15, {{0, T(1)}, {2, T(2)}}, U32)
      << alu(XOR, 8, 15, {{0, T(1)}, {2, T(2)}}, U32)
      << alu(NOT, 9, 15, {{2, T(1)}}, U32)
      << alu(LSHIFT, 10, 15, {{0, T(1)}, {2, T(2)}}, U32)
      << alu(RSHIFT, 11, 15, {{0, T(1)}, {2, T(2)}}, S32)
      << alu(RSHIFT, 12, 15, {{0, T(1)}, {2, T(2)}}, U32)
      << alu(IABS, 13, 15, {{2, T(1)}}, S32)
      << alu(LEADZERO, 14, 15, {{2, T(1)}}, U32)
      << alu(I2F, 15, 15, {{0, T(1)}}, S32)
      << alu(I2F, 16, 15, {{0, T(1, YYYY)}}, U32)
      << alu(F2I, 17, 15, {{0, T(18)}}, S32)
      << alu(F2I, 19, 15, {{0, T(18)}}, U32)
      << imm(alu(LSHIFT, 20, 15, {{0, T(1)}}, U32), 2, 2, 33)
      << alu(F2I, 21, 15, {{0, T(30)}}, U8)
      << alu(F2I, 22, 15, {{0, T(30)}}, S16)
      << alu(ADD, 23, 15, {{0, T(1)}, {2, absv(T(1))}}, S32)
      << alu(POPCOUNT, 24, 15, {{2, T(1)}}, U32)
      << alu(BITREV, 25, 15, {{0, T(2)}}, U32)
      << alu(MUL, 26, 15, {{0, T(1)}, {1, T(2)}}, S32)
      << alu(SIGN, 27, 15, {{2, T(1)}}, S32);
    expect_ok(m, p, "integer ops run");
    struct { uint32_t t; uint32_t v[4]; const char* name; } want[] = {
        {3, {8, uint32_t(-5), 0x80000000, 0x8000001f}, "add.s32 wraps"},
        {4, {uint32_t(-5), 7, 0x80000001, 0x80000000}, "ineg as add 0, -x"},
        {5, {uint32_t(-21), uint32_t(-21), uint32_t(-21), uint32_t(-21)}, "imullo0 scalar"},
        {6, {1, 0, 1, 0}, "and"},
        {7, {7, 0xfffffffb, 0x7fffffff, 0x8000001f}, "or"},
        {8, {6, 0xfffffffb, 0x7ffffffe, 0x8000001f}, "xor"},
        {9, {~5u, 6, 0x80000000, 0x7fffffff}, "not"},
        {10, {40, uint32_t(-28), 0xfffffffe, 0}, "lshift"},
        {11, {0, uint32_t(-2), 0x3fffffff, 0xffffffff}, "rshift.s32 arithmetic"},
        {12, {0, 0x3ffffffe, 0x3fffffff, 1}, "rshift.u32 logical"},
        {13, {5, 7, 0x7fffffff, 0x80000000}, "iabs"},
        {14, {29, 0, 1, 0}, "leadzero"},
        {17, {2, uint32_t(-2), 0x7fffffff, 0}, "f2i.s32 truncates, saturates, NaN 0"},
        {19, {2, 0, 3000000000u, 0}, "f2i.u32"},
        {20, {10, uint32_t(-14), 0xfffffffe, 0}, "lshift count & 31"},
        {21, {255, 0, 255, 0}, "f2i.u8 saturates"},
        {22, {300, uint32_t(-300), 32767, uint32_t(-1)}, "f2i.s16 saturates"},
        {23, {10, 0, 0xfffffffe, 0}, "integer abs modifier"},
        {24, {2, 30, 31, 1}, "popcount"},
        {25, {0xc0000000, 0x40000000, 0x80000000, 0xf8000000}, "bit_rev"},
        {26, {15, uint32_t(-14), 0x7fffffff, 0x80000000}, "mul.s32 low bits"},
        {27, {1, uint32_t(-1), 1, uint32_t(-1)}, "sign.s32"},
    };
    for (auto& w : want)
        for (int k = 0; k < 4; ++k) check(m.reg(w.t, k, 1) == w.v[k], w.name, m.reg(w.t, k, 1), w.v[k]);
    float i2f[4] = {5, -7, 2147483648.0f, -2147483648.0f};
    for (int k = 0; k < 4; ++k) {
        checkf(rf(m, 15, k), i2f[k], "i2f.s32");
        checkf(rf(m, 16, k), 4294967289.0f, "i2f.u32");
    }

    Machine m0 = machine();
    Prog q;
    q << alu(ADD, 3, 15, {{0, T(1)}, {2, T(2)}}, S32);
    expect_error(m0, q, "needs HALTI2", "integer type below HALTI2");
    Prog r;
    r << alu(AND, 3, 15, {{0, T(1)}, {2, T(2)}}, U32);
    expect_error(m0, r, "integer opcode", "integer opcode below HALTI2");
    Prog s;
    s << alu(AND, 3, 15, {{0, T(1)}, {2, T(2)}}, F32);
    expect_error(m, s, "type f32 is invalid", "and with type f32");
    Prog t;
    t << sat(alu(ADD, 3, 15, {{0, T(1)}, {2, T(2)}}, S32));
    expect_error(m, t, "SAT on a non-f32", "sat on integer");
}

void test_branch() {
    Machine m = machine();
    uni(m, 0, 1.5f, 0, 0, 0);
    uni(m, 1, 10, 10, 10, 10);
    uni(m, 2, 20, 20, 20, 20);
    uni(m, 3, 1, 1, 1, 1);
    for (uint32_t l = 0; l < kLanes; ++l) {
        m.reg(0, 0, l) = fu(float(l));
        m.reg(3, 0, l) = fu(float(l + 1));
        m.reg(4, 0, l) = fu(float(l & 1));
    }
    I b1 = branch(3);
    cond(b1, LT);
    src(b1, 0, T(0, XXXX));
    src(b1, 1, U(0, XXXX));
    Prog p;
    p << alu(MOV, 1, 15, {{2, U(1)}}) << b1 << alu(MOV, 1, 1, {{2, U(2)}}) << alu(ADD, 1, 2, {{0, T(1, YYYY)}, {2, U(3)}});
    expect_ok(m, p, "divergent branch runs");
    for (uint32_t l = 0; l < kLanes; ++l) {
        checkf(rf(m, 1, 0, l), l < 2 ? 10.0f : 20.0f, "branch taken per lane");
        checkf(rf(m, 1, 1, l), 11, "lanes reconverge");
    }
    check(m.executed == 14, "divergent executed count", m.executed);

    // loop with a per-lane trip count
    m.executed = 0;
    I b2 = branch(0);
    cond(b2, LT);
    src(b2, 0, T(2, XXXX));
    src(b2, 1, T(3, XXXX));
    Prog q;
    q << alu(ADD, 2, 1, {{0, T(2, XXXX)}, {2, U(3)}}) << b2;
    expect_ok(m, q, "loop runs");
    for (uint32_t l = 0; l < kLanes; ++l) checkf(rf(m, 2, 0, l), float(l + 1), "loop trip count");
    check(m.executed == 20, "loop executed count", m.executed);

    // unconditional skip; unary .not with type u32 as Mesa emits it on every core
    I b3 = branch(2);
    I b4 = branch(5);
    cond(b4, NOTC);
    type(b4, U32);
    src(b4, 0, T(4, XXXX));
    Prog r;
    r << b3 << alu(MOV, 5, 15, {{2, U(2)}}) << alu(MOV, 6, 15, {{2, U(1)}}) << b4 << alu(MOV, 7, 15, {{2, U(2)}});
    expect_ok(m, r, "branch.not runs");
    for (uint32_t l = 0; l < kLanes; ++l) {
        checkf(rf(m, 5, 0, l), 0, "unconditional branch skips");
        checkf(rf(m, 6, 0, l), 10, "after skip");
        checkf(rf(m, 7, 0, l), l & 1 ? 20.0f : 0.0f, "branch.not");
    }

    Prog s;
    s << branch(5);
    expect_error(m, s, "beyond the program end", "branch target range");
    I b5 = branch(1);
    cond(b5, NZ);
    src(b5, 0, T(4, XYZW));
    Prog t;
    t << b5;
    expect_error(m, t, "not a broadcast", "branch condition swizzle");
    I b6 = branch(1);
    cond(b6, GT);
    src(b6, 0, T(4, XXXX));
    Prog u;
    u << b6;
    expect_error(m, u, "binary condition", "binary condition with one source");
    I b7 = branch(1);
    dst(b7, 1);
    Prog v;
    v << b7;
    expect_error(m, v, "bits 12..31", "branch with destination bits");
    I b8 = branch(1);
    cond(b8, GT);
    Prog w;
    w << b8;
    expect_error(m, w, "COND", "condition without sources");
}

void test_kill() {
    Machine m = machine();
    uni(m, 0, 5, 5, 5, 5);
    uni(m, 1, 0.5f, 0, 0, 0);
    for (uint32_t l = 0; l < kLanes; ++l) m.reg(0, 0, l) = fu(float(l & 1));
    I k;
    op(k, TEXKILL);
    Prog p;
    p << k << alu(MOV, 1, 15, {{2, U(0)}});
    expect_ok(m, p, "kill runs");
    check(m.killed == 0xf, "unconditional kill", m.killed);
    checkf(rf(m, 1, 0, 0), 0, "no execution after kill");
    check(m.executed == 4, "kill executed count", m.executed);

    m.reset();
    for (uint32_t l = 0; l < kLanes; ++l) m.reg(0, 0, l) = fu(float(l & 1));
    I k2;
    op(k2, TEXKILL);
    cond(k2, NZ);
    src(k2, 0, T(0, XXXX));
    Prog q;
    q << k2 << alu(MOV, 1, 15, {{2, U(0)}});
    expect_ok(m, q, "conditional kill runs");
    check(m.killed == 0xa, "kill.nz lanes", m.killed);
    for (uint32_t l = 0; l < kLanes; ++l) checkf(rf(m, 1, 0, l), l & 1 ? 0.0f : 5.0f, "survivors continue");

    m.reset();
    for (uint32_t l = 0; l < kLanes; ++l) m.reg(0, 0, l) = fu(float(l));
    I k3;
    op(k3, TEXKILL);
    cond(k3, LT);
    src(k3, 0, T(0, XXXX));
    src(k3, 1, U(1, XXXX));
    Prog r;
    r << k3;
    expect_ok(m, r, "binary kill runs");
    check(m.killed == 0x1, "kill.lt lanes", m.killed);

    I k4;
    op(k4, TEXKILL);
    cond(k4, GT);
    src(k4, 0, T(0, XXXX));
    Prog s;
    s << k4;
    expect_error(m, s, "binary condition", "kill.gt with one source");
    I k5;
    op(k5, TEXKILL);
    cond(k5, NZ);
    src(k5, 0, T(0, XXXX));
    src(k5, 1, T(0, XXXX));
    Prog t;
    t << k5;
    expect_error(m, t, "with two sources", "kill.nz with two sources");
}

void test_derivatives() {
    Machine m = machine();
    for (uint32_t l = 0; l < kLanes; ++l) {
        float x = float(l & 1), y = float(l >> 1);
        m.reg(0, 0, l) = fu(x + 10 * y + 100 * x * y);
        m.reg(0, 1, l) = fu(2 * x);
    }
    Prog p;
    p << alu(DSX, 1, 15, {{0, T(0, swz(0, 1, 0, 1))}, {2, T(0, swz(0, 1, 0, 1))}})
      << alu(DSY, 2, 15, {{0, T(0, swz(0, 1, 0, 1))}, {2, T(0, swz(0, 1, 0, 1))}})
      << alu(DSX, 0, 1, {{0, T(0, XXXX)}, {2, T(0, XXXX)}});
    expect_ok(m, p, "derivatives run");
    for (uint32_t l = 0; l < kLanes; ++l) {
        checkf(rf(m, 1, 0, l), l < 2 ? 1.0f : 101.0f, "dsx fine per row");
        checkf(rf(m, 1, 1, l), 2.0f, "dsx second component");
        checkf(rf(m, 2, 0, l), l & 1 ? 110.0f : 10.0f, "dsy fine per column");
        checkf(rf(m, 2, 1, l), 0.0f, "dsy second component");
        checkf(rf(m, 0, 0, l), l < 2 ? 1.0f : 101.0f, "dsx in place reads before writes");
    }
    Prog q;
    q << alu(DSX, 1, 15, {{0, T(0)}, {2, T(1)}});
    expect_error(m, q, "differs from SRC0", "dsx operand mismatch");
}

void test_relative() {
    Config c;
    c.uniforms = 160;
    Machine m = machine(c);
    for (uint32_t i = 0; i < 160; ++i) uni(m, i, float(i * 10), float(i * 10 + 1), float(i * 10 + 2), float(i * 10 + 3));
    for (uint32_t l = 0; l < kLanes; ++l) {
        m.reg(0, 0, l) = fu(float(l) + 0.7f);
        m.reg(0, 1, l) = fu(-1.5f);
    }
    S u1{3, 2, XYZW};
    Prog p;
    p << alu(MOVAR, 0, 3, {{2, T(0)}})
      << alu(MOV, 1, 15, {{2, rel(U(2), 1)}})
      << alu(MOV, 4, 1, {{2, T(0, XXXX)}})
      << alu(MOV, 3, 15, {{2, u1}})
      << alu(MOV, 9, 15, {{2, rel(U(3), 2)}});
    p.v[2].set(13, 15, 1); // destination t4[a.x]
    p << alu(MOV, 2, 1, {{2, rel(T(4, XXXX), 1)}});
    expect_ok(m, p, "relative addressing runs");
    for (uint32_t l = 0; l < kLanes; ++l) {
        check(m.addr[0][l] == int32_t(l), "movar truncates", uint32_t(m.addr[0][l]));
        check(m.addr[1][l] == -1, "movar toward zero", uint32_t(m.addr[1][l]));
        checkf(rf(m, 1, 1, l), float((2 + l) * 10 + 1), "uniform u[2 + a.x]");
        checkf(rf(m, 4 + l, 0, l), float(l) + 0.7f, "destination t[4 + a.x]");
        checkf(rf(m, 2, 0, l), float(l) + 0.7f, "temp t[4 + a.x]");
        checkf(rf(m, 3, 2, l), 1302, "UNIFORM_1 is u[128 + reg]");
        checkf(rf(m, 9, 0, l), 20, "uniform u[3 + a.y]");
    }
    for (uint32_t l = 0; l < kLanes; ++l) m.reg(0, 0, l) = fu(float(l) * 100);
    Prog q;
    q << alu(MOVAR, 0, 1, {{2, T(0)}}) << alu(MOV, 1, 15, {{2, rel(U(2), 1)}});
    expect_error(m, q, "uniform index", "relative uniform out of range");
    Prog r;
    r << alu(MOVAR, 0, 1, {{2, T(0)}}) << alu(MOV, 1, 15, {{2, rel(T(2), 1)}});
    expect_error(m, r, "temp index", "relative temp out of range");
    Machine fresh = machine(c);
    Prog u;
    u << alu(MOVAR, 0, 1, {{2, T(0)}}) << alu(MOV, 1, 15, {{2, rel(U(2), 3)}});
    expect_error(fresh, u, "read before it was written", "address component read before MOVAR wrote it");

    Config c2;
    c2.halti = 2;
    Machine m2 = machine(c2);
    for (uint32_t i = 0; i < 8; ++i) uni(m2, i, float(i), 0, 0, 0);
    Prog s;
    s << imm(alu(MOVAI, 0, 2, {}, S32), 2, 1, 3) << alu(MOV, 1, 15, {{2, rel(U(1), 2)}});
    expect_ok(m2, s, "movai runs");
    checkf(rf(m2, 1, 0, 3), 4, "movai address");
}

void test_internal_tex() {
    Machine m = machine();
    for (uint32_t l = 0; l < kLanes; ++l) {
        m.internal[0][l] = fu(l & 1 ? 1.0f : 0.0f);
        m.reg(1, 0, l) = fu(float(l));
        m.reg(1, 1, l) = fu(0.5f);
    }
    Prog p;
    p << alu(MOV, 2, 15, {{2, S{1, 0, XXXX}}});
    expect_ok(m, p, "internal register runs");
    for (uint32_t l = 0; l < kLanes; ++l) checkf(rf(m, 2, 3, l), l & 1 ? 1.0f : 0.0f, "front face");

    uint32_t calls = 0, lanes_seen = 0, sampler_seen = 0, op_seen = 0;
    bool use_ok = true;
    m.tex = [&](const TexReq& r, uint32_t out[4][kLanes]) {
        ++calls;
        lanes_seen |= r.lanes;
        sampler_seen |= 1u << r.sampler;
        op_seen = r.opcode;
        use_ok &= r.use[0] && !r.use[1];
        for (uint32_t l = 0; l < kLanes; ++l)
            if (r.lanes >> l & 1)
                for (uint32_t c = 0; c < 4; ++c) out[c][l] = fu(uf(r.src[0][0][l]) * 100 + float(c) + float(r.sampler) * 1000);
    };
    I t;
    op(t, TEXLD);
    dst(t, 3, 15);
    t.set(27, 31, 3).set(35, 42, WZYX);
    src(t, 0, neg(T(1)));
    Prog q;
    q << t;
    expect_ok(m, q, "texld runs");
    check(calls == 1 && lanes_seen == 0xf && sampler_seen == 8 && op_seen == TEXLD && use_ok, "texld request", calls, lanes_seen);
    for (uint32_t l = 0; l < kLanes; ++l)
        for (uint32_t c = 0; c < 4; ++c) checkf(rf(m, 3, c, l), -float(l) * 100 + float(3 - c) + 3000, "texld TEX_SWIZ and modifiers");

    // sampler index relative to a.x: one request per distinct sampler
    calls = 0;
    sampler_seen = 0;
    for (uint32_t l = 0; l < kLanes; ++l) m.reg(5, 0, l) = fu(float(l >> 1));
    I t2 = t;
    t2.set(32, 34, 1);
    Prog r;
    r << alu(MOVAR, 0, 1, {{2, T(5)}}) << t2;
    expect_ok(m, r, "relative sampler runs");
    check(calls == 2 && sampler_seen == 0x18, "relative sampler groups", calls, sampler_seen);
    checkf(rf(m, 3, 3, 3), -300 + 4000, "relative sampler result");

    I t3 = t;
    src(t3, 1, T(1));
    Prog s;
    s << t3;
    expect_error(m, s, "SRC1 is unused", "texld with SRC1");
    I t4 = t;
    t4.set(127, 127, 1);
    Prog u;
    u << t4;
    expect_error(m, u, "DST_FULL", "texld bit 127");
    I t5;
    op(t5, TEXLDB);
    dst(t5, 3, 15);
    src(t5, 1, T(1));
    Prog v;
    v << t5;
    expect_error(m, v, "without a coordinate", "texldb without coordinate");
    Machine m2 = machine();
    Prog w;
    w << t;
    expect_error(m2, w, "TexFn", "texld without callback");
}

void test_call() {
    Machine m = machine();
    uni(m, 0, 1, 1, 1, 1);
    uni(m, 1, 2, 2, 2, 2);
    I c;
    op(c, CALL);
    target(c, 3);
    I r;
    op(r, RET);
    Prog p;
    p << c << alu(MOV, 1, 15, {{2, U(0)}}) << branch(5) << alu(MOV, 2, 15, {{2, U(1)}}) << r;
    expect_ok(m, p, "call/ret runs");
    checkf(rf(m, 1, 0), 1, "after return");
    checkf(rf(m, 2, 0), 2, "in subroutine");
    check(m.executed == 5 * 4, "call executed count", m.executed);
    Prog q;
    q << r;
    expect_error(m, q, "empty call stack", "ret without call");
    I c2;
    op(c2, CALL);
    target(c2, 0);
    Prog s;
    s << c2;
    expect_error(m, s, "call stack overflow", "recursion overflows");
}

void test_strict() {
    Machine m = machine();
    I x;
    op(x, 0x0b);
    Prog p;
    p << x;
    expect_error(m, p, "unknown opcode", "unknown opcode");
    I y;
    op(y, 0x24);
    Prog q;
    q << y;
    expect_error(m, q, "not simulated", "unsimulated opcode");

    I a = alu(MOV, 1, 15, {{2, U(0)}});
    a.set(28, 28, 1);
    Prog r;
    r << a;
    expect_error(m, r, "bits 28..31", "alu pattern bit 28");
    I b = alu(MOV, 1, 15, {{2, U(0)}});
    b.set(36, 36, 1);
    Prog r2;
    r2 << b;
    expect_error(m, r2, "bits 35..38", "alu pattern bit 36");
    Prog s;
    s << alu(MOV, 1, 15, {{1, T(0)}, {2, U(0)}});
    expect_error(m, s, "SRC1 is unused", "mov with SRC1");
    I d = alu(MOV, 1, 15, {{2, U(0)}});
    d.set(kSwz[0], kSwz[0] + 7, XYZW);
    Prog s2;
    s2 << d;
    expect_error(m, s2, "SRC0 is unused in this form but has SWIZ", "mov with SRC0 swizzle bits");
    I e = alu(ADD, 1, 15, {{0, T(0)}});
    Prog s3;
    s3 << e;
    expect_error(m, s3, "SRC2_USE must be 1", "add without SRC2");
    Prog t;
    t << cond(alu(ADD, 1, 15, {{0, T(0)}, {2, T(0)}}), GT);
    expect_error(m, t, "COND", "cond on add");
    Prog t2;
    t2 << cond(alu(SET, 1, 15, {{0, T(0)}, {1, T(0)}}), 20);
    expect_error(m, t2, "invalid condition", "invalid condition value");

    Prog u;
    u << alu(ADD, 1, 15, {{0, U(0)}, {2, U(1)}});
    expect_error(m, u, "one-const", "two uniforms");
    Prog u2;
    u2 << alu(MAD, 1, 15, {{0, U(0)}, {1, U(0, WZYX)}, {2, T(0)}});
    expect_ok(m, u2, "same uniform twice");
    Prog u3;
    u3 << alu(ADD, 1, 15, {{0, U(0)}, {2, rel(U(0), 1)}});
    expect_error(m, u3, "one-const", "direct and relative uniform");
    Config nc;
    nc.one_const_limit = false;
    Machine mn = machine(nc);
    expect_ok(mn, u, "two uniforms without the limit");

    Prog v;
    v << alu(DP2, 1, 15, {{0, T(0)}, {1, T(0)}});
    expect_error(m, v, "dp2 needs HALTI2", "dp2 below HALTI2");
    Prog w;
    w << alu(MOV, 70, 15, {{2, T(0)}});
    expect_error(m, w, "beyond the temp count", "destination beyond temps");
    Prog w2;
    w2 << alu(MOV, 1, 15, {{2, T(64)}});
    expect_error(m, w2, "beyond the temp count", "source beyond temps");
    Prog w3;
    w3 << alu(MOV, 1, 15, {{2, U(256)}});
    expect_error(m, w3, "beyond the uniform count", "uniform beyond count");
    Prog w4;
    w4 << alu(MOV, 1, 15, {{2, S{4, 0, XYZW}}});
    expect_error(m, w4, "register group", "register group 4");
    Prog w5;
    w5 << alu(MOV, 1, 15, {{2, S{1, 1, XYZW}}});
    expect_error(m, w5, "internal register", "internal register 1");
    Prog w6;
    w6 << alu(MOV, 1, 15, {{2, rel(T(0), 5)}});
    expect_error(m, w6, "invalid AMODE", "source amode 5");
    Prog x1;
    x1 << alu(DIV, 1, 3, {{1, T(0)}, {2, T(0)}});
    expect_error(m, x1, "fast transcendentals", "div without fast transcendentals");
    I nd = alu(ADD, 1, 15, {{0, T(0)}, {2, T(0)}});
    nd.set(12, 12, 0);
    Prog x2;
    x2 << nd;
    expect_error(m, x2, "DST_USE", "add without DST_USE");
    Prog x3;
    x3 << alu(ADD, 1, 0, {{0, T(0)}, {2, T(0)}});
    expect_error(m, x3, "empty write mask", "add with empty mask");
    I th = alu(MOV, 1, 15, {{2, T(0)}});
    th.set(109, 109, 1);
    Prog x4;
    x4 << th;
    expect_error(m, x4, "thread select", "thread select bit");
    Prog x5;
    x5 << alu(MOV, 1, 15, {{2, T(0)}}, S8);
    expect_error(m, x5, "type s8 is invalid", "mov type s8");

    // every instruction is decoded up front; the error list is capped
    Prog many;
    for (int i = 0; i < 40; ++i) many << a;
    m.errors.clear();
    check(!run(m, many) && m.errors.size() == Machine::kMaxErrors + 1, "error list cap", m.errors.size());
    // unreached code is still checked
    Prog unreached;
    unreached << branch(2) << a;
    expect_error(m, unreached, "bits 28..31", "unreached instruction decoded");

    Prog loop;
    loop << branch(0);
    m.errors.clear();
    check(!run(m, loop, 0xf, 1000) && !m.errors.empty() && m.errors[0].find("budget") != std::string::npos, "budget");
}

void test_fast_transcendentals() {
    Config c;
    c.halti = 5;
    c.fast_transcendentals = true;
    Machine m = machine(c);
    uni(m, 0, 8, 1, 4, 0.5f);
    auto rtz = [](I i) { return i.set(32, 33, 1); };
    Prog p;
    p << rtz(alu(LOG, 1, 3, {{2, U(0)}}))
      << rtz(alu(DIV, 2, 3, {{1, U(0, YYYY)}, {2, U(0, ZZZZ)}}))
      << rtz(alu(SIN, 3, 3, {{2, U(0, WWWW)}}))
      << rtz(alu(COS, 4, 3, {{2, U(0, YYYY)}}))
      << alu(EXP, 5, 15, {{2, U(0, YYYY)}})
      << rtz(alu(LOG, 6, 3, {{2, U(0, YYYY)}}));
    expect_ok(m, p, "fast transcendentals run");
    for (uint32_t l = 0; l < kLanes; ++l) {
        checkf(rf(m, 1, 0, l) * rf(m, 1, 1, l), 3, "log2 = x * y");
        check(rf(m, 1, 0, l) != 3 && rf(m, 1, 1, l) != 1, "log split is not (v, 1)");
        checkf(rf(m, 2, 0, l) * rf(m, 2, 1, l), 0.25f, "div = x * y");
        checkf(rf(m, 3, 0, l) * rf(m, 3, 1, l), 1, "sin(x*pi) = x * y", 1e-6f);
        checkf(rf(m, 4, 0, l) * rf(m, 4, 1, l), -1, "cos(x*pi) = x * y", 1e-6f);
        checkf(rf(m, 5, 2, l), 2, "exp not split");
        checkf(rf(m, 6, 0, l) * rf(m, 6, 1, l), 0, "log2(1) = 0");
    }
    Prog q;
    q << rtz(alu(LOG, 1, 15, {{2, U(0)}}));
    expect_error(m, q, "must write .xy", "split needs .xy");
    Prog r;
    r << alu(LOG, 1, 3, {{2, U(0)}});
    expect_error(m, r, "RMODE rtz", "split needs rtz");
}

void test_disasm() {
    I a = alu(ADD, 1, 3, {{0, neg(T(2, WZYX))}, {2, rel(U(5), 1)}}, S32);
    std::string s = disasm(a.w);
    check(s.find("add.s32 t1.xy__") == 0 && s.find("-t2.wzyx") != std::string::npos && s.find("u5[a.x].xyzw") != std::string::npos,
          "disasm add");
    I b = branch(7);
    cond(b, LT);
    src(b, 0, T(0, XXXX));
    imm(b, 1, 0, f20(1.0f));
    std::string t = disasm(b.w);
    check(t.find("branch.lt void, t0.xxxx, 1:f20, 7") == 0, "disasm branch");
    if (g_verbose) std::printf("  %s\n  %s\n", s.c_str(), t.c_str());
}

} // namespace

// STORE: COMPS dwords of SRC2 at SRC0.x + SRC1.x, holes skipped, u32 with DENORM and no destination; atomics on one
// dword lane by lane, the old value to one component, SRC2.y the new value of compare-exchange, min/max by type
void test_store() {
    Config c;
    c.halti = 2;
    Machine m = machine(c);
    std::vector<uint32_t> mem(64, 5);
    m.mem = [&](uint32_t a, uint32_t& v) {
        if (a < 0x400 || a - 0x400 >= mem.size() * 4) return false;
        v = mem[(a - 0x400) / 4];
        return true;
    };
    m.store = [&](uint32_t a, uint32_t v) {
        if (a < 0x400 || a - 0x400 >= mem.size() * 4) return false;
        mem[(a - 0x400) / 4] = v;
        return true;
    };
    m.uniforms[0] = 0x400;
    for (uint32_t l = 0; l < 4; ++l)
        for (uint32_t k = 0; k < 4; ++k) m.reg(1, k, l) = k ? 10 * k + l : 16 * l;
    auto store = [](uint32_t mask, uint32_t t) {
        I i;
        op(i, STORE);
        i.set(23, 26, mask).set(42, 42, 1);
        src(i, 0, U(0, XXXX)), src(i, 1, T(1, XXXX)), src(i, 2, T(1, YZWX));
        type(i, t);
        return i;
    };
    Prog p;
    p << store(0xb, U32);
    m.errors.clear();
    check(run(m, p, 0xf), "store runs");
    bool ok = true;
    for (uint32_t l = 0; l < 4; ++l)
        for (uint32_t k = 0; k < 4; ++k) ok &= mem[4 * l + k] == (k == 2 ? 5 : k == 3 ? 16 * l : 10 * (k + 1) + l);
    check(ok, "store dwords of the mask per lane, holes kept");
    Prog f;
    f << store(0x1, F32);
    expect_error(m, f, "u32", "store of type f32");
    I nd = store(0x1, U32);
    nd.set(42, 42, 0);
    Prog n;
    n << nd;
    expect_error(m, n, "DENORM", "store without DENORM");
    I wd = store(0x1, U32);
    wd.set(16, 22, 3);
    Prog w;
    w << wd;
    expect_error(m, w, "destination", "store with a destination register");
    // atomics at dword 32 (byte offset 128 in SRC1): lanes in order
    for (uint32_t l = 0; l < 4; ++l) m.reg(2, 0, l) = 128, m.reg(2, 1, l) = l == 2 ? 0xfffffffeu : 1 + l, m.reg(2, 2, l) = 99 + l;
    mem[32] = 7;
    Prog a;
    a << alu(ATOM_ADD, 3, 0x2, {{0, U(0, XXXX)}, {1, T(2, XXXX)}, {2, T(2, YYYY)}}, U32);
    check(run(m, a, 0xf) && mem[32] == 7 + 1 + 2 - 2 + 4 && m.reg(3, 1, 0) == 7 && m.reg(3, 1, 1) == 8 && m.reg(3, 1, 3) == 8,
          "atomic add lane by lane, old values");
    Prog mn;
    mem[32] = 3;
    mn << alu(ATOM_MIN, 3, 0x1, {{0, U(0, XXXX)}, {1, T(2, XXXX)}, {2, T(2, YYYY)}}, S32);
    check(run(m, mn, 0xf) && mem[32] == 0xfffffffeu, "signed atomic min");
    mem[32] = 3;
    Prog mu;
    mu << alu(ATOM_MIN, 3, 0x1, {{0, U(0, XXXX)}, {1, T(2, XXXX)}, {2, T(2, YYYY)}}, U32);
    check(run(m, mu, 0xf) && mem[32] == 1, "unsigned atomic min");
    mem[32] = 100;
    Prog cx;
    cx << alu(ATOM_CMPXCHG, 3, 0x1, {{0, U(0, XXXX)}, {1, T(2, XXXX)}, {2, T(2, ZYYY)}}, U32);
    check(run(m, cx, 0xf) && mem[32] == 2 && m.reg(3, 0, 1) == 100, "compare-exchange: comparand x, new value y");
    Prog two;
    two << alu(ATOM_ADD, 3, 0x3, {{0, U(0, XXXX)}, {1, T(2, XXXX)}, {2, T(2, YYYY)}}, U32);
    expect_error(m, two, "more than one", "atomic writing two components");
}

// LOAD: dwords x.. of the write mask from SRC1.x + SRC0.x per lane, u32 only, masks from x without holes, HALTI2;
// unaligned or unmapped addresses are errors
void test_load() {
    Config c;
    c.halti = 2;
    Machine m = machine(c);
    std::vector<uint32_t> mem(64);
    for (uint32_t i = 0; i < mem.size(); ++i) mem[i] = 0x1000u * i + 7;
    m.mem = [&](uint32_t a, uint32_t& v) {
        if (a < 0x400 || a - 0x400 >= mem.size() * 4) return false;
        v = mem[(a - 0x400) / 4];
        return true;
    };
    m.uniforms[0] = 0x400;
    for (uint32_t l = 0; l < kLanes; ++l) m.reg(1, 0, l) = 8 * l, m.reg(1, 1, l) = 4;
    seti(m, 2, 9, 9, 9, 9);
    seti(m, 3, 9, 9, 9, 9);
    Prog p;
    p << alu(LOAD, 2, 0x7, {{0, T(1, XXXX)}, {1, U(0, XXXX)}}, U32) << alu(LOAD, 3, 0x1, {{0, T(1, YYYY)}, {1, U(0, XXXX)}}, U32);
    expect_ok(m, p, "load runs");
    bool ok = true;
    for (uint32_t l = 0; l < kLanes; ++l)
        for (uint32_t k = 0; k < 4; ++k) ok &= m.reg(2, k, l) == (k < 3 ? mem[2 * l + k] : 9) && m.reg(3, k, l) == (k ? 9 : mem[1]);
    check(ok, "load dwords per lane, the rest kept");
    Prog f;
    f << alu(LOAD, 2, 0x1, {{0, T(1, XXXX)}, {1, U(0, XXXX)}}, F32);
    expect_error(m, f, "u32", "load of type f32");
    Prog h;
    h << alu(LOAD, 2, 0x5, {{0, T(1, XXXX)}, {1, U(0, XXXX)}}, U32);
    expect_error(m, h, "contiguous", "load mask with a hole");
    for (uint32_t l = 0; l < kLanes; ++l) m.reg(1, 2, l) = 2, m.reg(1, 3, l) = 0x1000;
    Prog u;
    u << alu(LOAD, 2, 0x1, {{0, T(1, ZZZZ)}, {1, U(0, XXXX)}}, U32);
    expect_error(m, u, "unaligned", "unaligned load");
    Prog o;
    o << alu(LOAD, 2, 0x1, {{0, T(1, WWWW)}, {1, U(0, XXXX)}}, U32);
    expect_error(m, o, "unmapped", "load past the memory");
    Config c1;
    c1.halti = 1;
    Machine m1 = machine(c1);
    expect_error(m1, p, "HALTI2", "load before HALTI2");
}

int main(int argc, char** argv) {
    g_verbose = argc > 1 && argv[1][0] == '-' && argv[1][1] == 'v';
    test_float_alu();
    test_scalar();
    test_select_cmp_set();
    test_immediates();
    test_integer();
    test_branch();
    test_kill();
    test_derivatives();
    test_relative();
    test_internal_tex();
    test_call();
    test_strict();
    test_fast_transcendentals();
    test_disasm();
    test_load();
    test_store();
    std::printf("vivante-gc shader simulator: %u checks, %u failed\n", g_checks, g_fails);
    return g_fails ? 1 : 0;
}
