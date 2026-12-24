// Host test of the SM4 (VGPU10) token stream decoder: hand-assembled programs run on the IR interpreter
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "sm4_decode.h"
#include "core/shader/interp.h"
#include <cmath>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <random>
#include <vector>

using namespace gpu::shader;
namespace ip = gpu::shader::interp;
namespace sm4 = svgaemu::sm4;

static int fails, checks;
#define CHECK(c)                                                                                                       \
    do {                                                                                                               \
        ++checks;                                                                                                      \
        if (!(c)) {                                                                                                    \
            printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c);                                                         \
            ++fails;                                                                                                   \
        }                                                                                                              \
    } while (0)

static uint32_t fb(float f) {
    uint32_t u;
    memcpy(&u, &f, 4);
    return u;
}
static float bf(uint32_t u) {
    float f;
    memcpy(&f, &u, 4);
    return f;
}

// ---- tiny assembler: operand encodings per VGPU10ShaderTokens.h
using Toks = std::vector<uint32_t>;
enum : uint32_t { kT = 0, kV = 1, kO = 2, kX = 3, kI = 4, kS = 6, kR = 7, kCB = 8, kODepth = 12, kNullR = 13 };
enum : uint32_t { kMx = 1, kMy = 2, kMz = 4, kMw = 8, kMall = 15 };

static uint32_t sw(const char* s) {
    uint32_t r = 0;
    const size_t n = strlen(s);
    for (size_t i = 0; i < 4; ++i) {
        const char c = s[i < n ? i : n - 1];
        r |= static_cast<uint32_t>(c == 'x' ? 0 : c == 'y' ? 1 : c == 'z' ? 2 : 3) << (2 * i);
    }
    return r;
}
static Toks dreg(uint32_t type, uint32_t reg, uint32_t mask = kMall) {
    return {2u | mask << 4 | type << 12 | 1u << 20, reg};
}
static Toks sreg(uint32_t type, uint32_t reg, const char* s = "xyzw", uint32_t mod = 0) {
    Toks t{2u | 1u << 2 | sw(s) << 4 | type << 12 | 1u << 20};
    if (mod) t[0] |= 1u << 31, t.push_back(1u | mod << 6);
    t.push_back(reg);
    return t;
}
static Toks sel1(uint32_t type, uint32_t reg, uint32_t comp) {
    return {2u | 2u << 2 | comp << 4 | type << 12 | 1u << 20, reg};
}
static Toks imm1(uint32_t v) { return {1u | kI << 12, v}; }
static Toks immf(float v) { return imm1(fb(v)); }
static Toks imm4(uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
    return {2u | 1u << 2 | sw("xyzw") << 4 | kI << 12, a, b, c, d};
}
static Toks imm4f(float a, float b, float c, float d) { return imm4(fb(a), fb(b), fb(c), fb(d)); }
static Toks cb(uint32_t slot, uint32_t idx, const char* s = "xyzw") {
    return {2u | 1u << 2 | sw(s) << 4 | kCB << 12 | 2u << 20, slot, idx};
}
static Toks cb_rel(uint32_t slot, uint32_t idx, uint32_t rreg, uint32_t rcomp, const char* s = "xyzw") {
    Toks t{2u | 1u << 2 | sw(s) << 4 | kCB << 12 | 2u << 20 | 3u << 25, slot, idx};
    const Toks r = sel1(kT, rreg, rcomp);
    t.insert(t.end(), r.begin(), r.end());
    return t;
}
// x#[idx] or x#[idx + r.c] as destination (mask) or source (select-1 component)
static Toks xreg(bool d, uint32_t arr, uint32_t idx, uint32_t mc, int rreg = -1, uint32_t rcomp = 0) {
    Toks t{2u | (d ? 0u : 2u << 2) | mc << 4 | kX << 12 | 2u << 20 | (rreg >= 0 ? 3u << 25 : 0u), arr, idx};
    if (rreg >= 0) {
        const Toks r = sel1(kT, static_cast<uint32_t>(rreg), rcomp);
        t.insert(t.end(), r.begin(), r.end());
    }
    return t;
}
static Toks nullr() { return {kNullR << 12}; }
static Toks res(uint32_t n, const char* s = "xyzw") { return sreg(kR, n, s); }
static Toks smp(uint32_t n) { return {kS << 12 | 1u << 20, n}; }

struct Asm {
    Toks t;
    explicit Asm(bool ps, uint32_t minor = 0) : t{(ps ? 0u : 1u) << 16 | 4u << 4 | minor, 0} {}
    void op(uint32_t opc, std::initializer_list<Toks> ops = {}, uint32_t flags = 0, uint32_t ext = 0) {
        size_t n = 1 + (ext ? 1 : 0);
        for (const Toks& o : ops) n += o.size();
        t.push_back(opc | flags | static_cast<uint32_t>(n) << 24 | (ext ? 1u << 31 : 0));
        if (ext) t.push_back(ext);
        for (const Toks& o : ops) t.insert(t.end(), o.begin(), o.end());
    }
    Toks done() {
        t[1] = static_cast<uint32_t>(t.size());
        return t;
    }
    // declarations
    void temps(uint32_t n) { op(104, {{n}}); }
    void xtemp(uint32_t num, uint32_t len, uint32_t comps) { op(105, {{num, len, comps}}); }
    void cbuf(uint32_t slot, uint32_t n) { op(89, {{2u | 1u << 2 | sw("xyzw") << 4 | kCB << 12 | 2u << 20, slot, n}}); }
    void input(uint32_t r, uint32_t m) { op(95, {dreg(kV, r, m)}); }
    void input_sgv(uint32_t r, uint32_t m, uint32_t name) { op(96, {dreg(kV, r, m), {name}}); }
    void input_ps(uint32_t mode, uint32_t r, uint32_t m) { op(98, {dreg(kV, r, m)}, mode << 11); }
    void input_ps_siv(uint32_t mode, uint32_t r, uint32_t m, uint32_t name) {
        op(100, {dreg(kV, r, m), {name}}, mode << 11);
    }
    void input_ps_sgv(uint32_t r, uint32_t m, uint32_t name) { op(99, {dreg(kV, r, m), {name}}); }
    void output(uint32_t r, uint32_t m) { op(101, {dreg(kO, r, m)}); }
    void output_siv(uint32_t r, uint32_t m, uint32_t name) { op(103, {dreg(kO, r, m), {name}}); }
    void output_depth() { op(101, {{1u | kODepth << 12}}); }
    void resource(uint32_t n, uint32_t dim, uint32_t ret) {
        op(88, {{kR << 12 | 1u << 20, n}, {ret * 0x1111u}}, dim << 11);
    }
    void sampler(uint32_t n, uint32_t mode) { op(90, {smp(n)}, mode << 11); }
};

// Opcodes and flags used below (VGPU10_OPCODE_*)
enum : uint32_t {
    ADD = 0,
    AND = 1,
    BREAKC = 3,
    CALL = 4,
    CONTINUEC = 8,
    DISCARD = 13,
    ELSE = 18,
    ENDIF = 21,
    ENDLOOP = 22,
    FTOI = 27,
    FTOU = 28,
    IADD = 30,
    IF = 31,
    IGE = 33,
    ILT = 34,
    IMAD = 35,
    IMUL = 38,
    ISHL = 41,
    ITOF = 43,
    LD = 45,
    LD_MS = 46,
    LOOP = 48,
    MAD = 50,
    MOV = 54,
    MOVC = 55,
    MUL = 56,
    RESINFO = 61,
    RET = 62,
    SAMPLE = 69,
    SAMPLE_C = 70,
    SAMPLE_C_LZ = 71,
    SAMPLE_L = 72,
    SAMPLE_D = 73,
    SAMPLE_B = 74,
    UDIV = 78,
};
constexpr uint32_t kNZ = 1u << 18, kSat = 1u << 13;
constexpr uint32_t kNeg = 1, kAbs = 2;
constexpr uint32_t kConstant = 1, kLinear = 2, kNoPersp = 4;
constexpr uint32_t kPos = 1, kClip = 2, kVid = 6, kFace = 9;
static uint32_t offsets(int u, int v, int w) {
    return 1u | (static_cast<uint32_t>(u) & 15) << 9 | (static_cast<uint32_t>(v) & 15) << 13 |
           (static_cast<uint32_t>(w) & 15) << 17;
}

constexpr uint32_t CUT = 9, EMIT = 19, EMITTHENCUT = 20, EMIT_STREAM = 117;
// v[vertex][reg] of a GS: declaration (mask) or source, the vertex relative to r.c plus vertex
static Toks gsin(bool d, uint32_t vertex, uint32_t reg, uint32_t mc, int rreg = -1, uint32_t rcomp = 0) {
    Toks t{2u | (d ? 0u : 1u << 2) | mc << 4 | kV << 12 | 2u << 20 | (rreg >= 0 ? 3u << 22 : 0u), vertex};
    if (rreg >= 0) {
        const Toks r = sel1(kT, static_cast<uint32_t>(rreg), rcomp);
        t.insert(t.end(), r.begin(), r.end());
    }
    t.push_back(reg);
    return t;
}
static Toks vprim() { return {1u | 11u << 12}; }

// ---- running decoded modules
static bool decode(const Toks& t, Module& m) {
    const char* e = sm4::decode(t.data(), t.size(), m);
    if (e) printf("decode: %s\n", e);
    return !e;
}
static uint32_t find_io(const usr::Vec<Io>& v, Sem s, uint8_t idx) {
    for (uint32_t i = 0; i < v.size(); ++i)
        if (v[i].sem == s && v[i].index == idx) return i;
    return ~0u;
}
static uint32_t count_op(const Module& m, Op op) {
    uint32_t n = 0;
    for (const Inst& in : m.code) n += in.op == op;
    return n;
}

struct Runner {
    ip::Program* p = nullptr;
    ip::Machine mc;
    explicit Runner(const Module& m) {
        p = ip::create(m);
        if (p) mc.bind(p);
    }
    ~Runner() { ip::destroy(p); }
    void in(uint32_t slot, uint32_t l, uint32_t x, uint32_t y, uint32_t z, uint32_t w) {
        ip::Reg* r = mc.in(slot);
        r->v[0][l] = x, r->v[1][l] = y, r->v[2][l] = z, r->v[3][l] = w;
    }
    uint32_t out(uint32_t slot, uint32_t c, uint32_t l) { return mc.out(slot)->v[c][l]; }
    float outf(uint32_t slot, uint32_t c, uint32_t l) { return bf(out(slot, c, l)); }
};

// ---- VS: position transform, varyings with swizzle and modifiers, vertex id in .y, mixed generic / clip register
static void test_vs() {
    Asm a(false);
    a.cbuf(0, 4);
    a.input(0, kMall);
    a.input(1, kMx | kMy);
    a.input_sgv(2, kMy, kVid);
    a.output_siv(0, kMall, kPos);
    a.output(1, kMall);
    a.output(2, kMx | kMy);
    a.output_siv(2, kMz | kMw, kClip);
    a.output_siv(3, kMx, kClip);
    a.temps(2);
    a.op(MUL, {dreg(kT, 0), sreg(kV, 0, "x"), cb(0, 0)});
    a.op(MAD, {dreg(kT, 0), sreg(kV, 0, "y"), cb(0, 1), sreg(kT, 0)});
    a.op(MAD, {dreg(kT, 0), sreg(kV, 0, "z"), cb(0, 2), sreg(kT, 0)});
    a.op(MAD, {dreg(kO, 0), sreg(kV, 0, "w"), cb(0, 3), sreg(kT, 0)});
    a.op(MOV, {dreg(kO, 1, kMx | kMy), sreg(kV, 1, "yx", kNeg)});
    a.op(ADD, {dreg(kO, 1, kMz), sreg(kV, 1, "x", kAbs), immf(0.5f)});
    a.op(ITOF, {dreg(kO, 1, kMw), sel1(kV, 2, 1)});
    a.op(MOV, {dreg(kO, 2), imm4f(1, 2, 3, 4)});
    a.op(MOV, {dreg(kO, 3, kMx), sreg(kV, 0, "x", kNeg)});
    a.op(RET);
    Module m;
    if (!decode(a.done(), m)) {
        CHECK(false);
        return;
    }
    CHECK(m.stage == Stage::kVertex && m.inputs.size() == 3 && m.outputs.size() == 5);
    const uint32_t i0 = find_io(m.inputs, Sem::kGeneric, 0), i1 = find_io(m.inputs, Sem::kGeneric, 1),
                   iv = find_io(m.inputs, Sem::kVertexId, 0);
    const uint32_t op = find_io(m.outputs, Sem::kPosition, 0), o1 = find_io(m.outputs, Sem::kGeneric, 1);
    const uint32_t o2 = find_io(m.outputs, Sem::kGeneric, 2), c0 = find_io(m.outputs, Sem::kClipDist, 0),
                   c1 = find_io(m.outputs, Sem::kClipDist, 1);
    CHECK(i0 != ~0u && i1 != ~0u && iv != ~0u && op != ~0u && o1 != ~0u && o2 != ~0u && c0 != ~0u && c1 != ~0u);
    if (fails) return;
    CHECK(m.inputs[i1].mask == 3 && m.outputs[o2].mask == 3 && m.outputs[c0].mask == 0xc && m.outputs[c1].mask == 1);
    Runner r(m);
    CHECK(r.p);
    if (!r.p) return;
    const float mat[16] = {2, 0, 0, 0, 0, 3, 0, 0, 0, 0, 4, 0, 10, 20, 30, 1}; // column vectors cb0[k] = column k
    r.mc.set_cbuf(0, reinterpret_cast<const uint8_t*>(mat), sizeof(mat));
    for (uint32_t l = 0; l < 4; ++l) {
        r.in(i0, l, fb(1.0f + l), fb(2.0f), fb(-1.0f), fb(1.0f));
        r.in(i1, l, fb(l - 1.5f), fb(0.25f * l), 0, 0);
        r.in(iv, l, 100 + l, 0, 0, 0);
    }
    r.mc.run(0xf, false);
    for (uint32_t l = 0; l < 4; ++l) {
        CHECK(r.outf(op, 0, l) == 2.0f * (1 + l) + 10 && r.outf(op, 1, l) == 26 && r.outf(op, 2, l) == 26 &&
              r.outf(op, 3, l) == 1);
        CHECK(r.outf(o1, 0, l) == -0.25f * l && r.outf(o1, 1, l) == -(l - 1.5f));
        CHECK(r.outf(o1, 2, l) == std::fabs(l - 1.5f) + 0.5f && r.outf(o1, 3, l) == 100.0f + l);
        CHECK(r.outf(o2, 0, l) == 1 && r.outf(o2, 1, l) == 2 && r.outf(c0, 2, l) == 3 && r.outf(c0, 3, l) == 4);
        CHECK(r.outf(c1, 0, l) == -(1.0f + l));
    }
}

// ---- PS: movc bit test, integer ops with negate, udiv by zero, ftoi / ftou saturation and NaN
static int32_t ref_ftoi(float f) {
    if (std::isnan(f)) return 0;
    if (f >= 2147483648.0f) return INT32_MAX;
    if (f <= -2147483648.0f) return INT32_MIN;
    return static_cast<int32_t>(f);
}
static uint32_t ref_ftou(float f) {
    if (std::isnan(f) || f <= 0) return 0;
    if (f >= 4294967296.0f) return UINT32_MAX;
    return static_cast<uint32_t>(f);
}

static void test_ps_int() {
    Asm a(true);
    a.input_ps(kConstant, 1, kMall);
    a.input_ps(kLinear, 2, kMall);
    for (uint32_t k = 0; k < 4; ++k) a.output(k, kMall);
    a.temps(3);
    a.op(MOVC, {dreg(kO, 0), sreg(kV, 1), sreg(kV, 2), immf(9)});
    {
        const Toks negw{2u | 2u << 2 | 3u << 4 | kV << 12 | 1u << 20 | 1u << 31, 1u | kNeg << 6, 1}; // -v1.w
        a.op(IADD, {dreg(kT, 0, kMx), sel1(kV, 1, 2), negw});
    }
    a.op(IMAD, {dreg(kT, 0, kMy), sel1(kV, 1, 2), sel1(kV, 1, 3), imm1(5)});
    a.op(IMUL, {nullr(), dreg(kT, 0, kMz), sel1(kV, 1, 2), imm1(static_cast<uint32_t>(-3))});
    a.op(ISHL, {dreg(kT, 0, kMw), sel1(kV, 1, 2), imm1(33)});
    a.op(MOV, {dreg(kO, 1), sreg(kT, 0)});
    a.op(UDIV, {dreg(kT, 1, kMx), dreg(kT, 1, kMy), sel1(kV, 1, 2), sel1(kV, 1, 3)});
    a.op(UDIV, {nullr(), dreg(kT, 1, kMz), sel1(kV, 1, 2), imm1(3)});
    a.op(UDIV, {dreg(kT, 1, kMw), nullr(), imm1(100), sel1(kV, 1, 3)});
    a.op(MOV, {dreg(kO, 2), sreg(kT, 1)});
    a.op(FTOI, {dreg(kT, 2, kMx), sel1(kV, 2, 0)});
    a.op(FTOU, {dreg(kT, 2, kMy), sel1(kV, 2, 1)});
    {
        Toks negz{2u | 2u << 2 | 2u << 4 | kV << 12 | 1u << 20 | 1u << 31, 1u | kNeg << 6, 2};
        Toks absw{2u | 2u << 2 | 3u << 4 | kV << 12 | 1u << 20 | 1u << 31, 1u | kAbs << 6, 2};
        a.op(FTOI, {dreg(kT, 2, kMz), negz});
        a.op(FTOU, {dreg(kT, 2, kMw), absw});
    }
    a.op(MOV, {dreg(kO, 3), sreg(kT, 2)});
    a.op(RET);
    Module m;
    if (!decode(a.done(), m)) {
        CHECK(false);
        return;
    }
    const uint32_t v1 = find_io(m.inputs, Sem::kGeneric, 1), v2 = find_io(m.inputs, Sem::kGeneric, 2);
    CHECK(v1 != ~0u && v2 != ~0u && m.inputs[v1].interp == Interp::kFlat && m.inputs[v2].interp == Interp::kSmooth);
    uint32_t o[4];
    for (uint8_t k = 0; k < 4; ++k) {
        o[k] = find_io(m.outputs, Sem::kColor, k);
        CHECK(o[k] != ~0u);
    }
    if (fails) return;
    const uint32_t vi[4][4] = {
        {0, 0x80000000u, 7, 2}, {1, 0, static_cast<uint32_t>(-7), 0}, {~0u, 0, 100, 3}, {0, 0, 0, 0}};
    const float vf[4][4] = {{3e9f, -1, 1.5f, -5e9f},
                            {NAN, NAN, NAN, NAN},
                            {-3e9f, 5e9f, -2.7f, -2.5f},
                            {2147483520.0f, 0.99f, 0, 4294967296.0f}};
    Runner r(m);
    if (!r.p) {
        CHECK(false);
        return;
    }
    for (uint32_t l = 0; l < 4; ++l) {
        r.in(v1, l, vi[l][0], vi[l][1], vi[l][2], vi[l][3]);
        r.in(v2, l, fb(vf[l][0]), fb(vf[l][1]), fb(vf[l][2]), fb(vf[l][3]));
    }
    CHECK(r.mc.run(0xf, true) == 0xf);
    for (uint32_t l = 0; l < 4; ++l) {
        const uint32_t z = vi[l][2], w = vi[l][3];
        for (uint32_t c = 0; c < 4; ++c) CHECK(r.out(o[0], c, l) == (vi[l][c] ? fb(vf[l][c]) : fb(9.0f)));
        CHECK(r.out(o[1], 0, l) == z - w && r.out(o[1], 1, l) == z * w + 5 &&
              r.out(o[1], 2, l) == z * static_cast<uint32_t>(-3));
        CHECK(r.out(o[1], 3, l) == z << 1);
        CHECK(r.out(o[2], 0, l) == (w ? z / w : ~0u) && r.out(o[2], 1, l) == (w ? z % w : ~0u));
        CHECK(r.out(o[2], 2, l) == z % 3 && r.out(o[2], 3, l) == (w ? 100 / w : ~0u));
        CHECK(static_cast<int32_t>(r.out(o[3], 0, l)) == ref_ftoi(vf[l][0]) && r.out(o[3], 1, l) == ref_ftou(vf[l][1]));
        CHECK(static_cast<int32_t>(r.out(o[3], 2, l)) == ref_ftoi(-vf[l][2]) &&
              r.out(o[3], 3, l) == ref_ftou(std::fabs(vf[l][3])));
    }
}

// ---- PS: loops with breakc / continuec, indexable temp with relative writes and reads, if_z / else
static void test_ps_loop() {
    Asm a(true);
    a.input_ps(kConstant, 1, kMx);
    a.output(0, kMall);
    a.temps(3);
    a.xtemp(0, 4, 4);
    a.op(MOV, {dreg(kT, 0), imm4(0, 0, 0, 0)});
    a.op(LOOP);
    a.op(IGE, {dreg(kT, 1, kMx), sel1(kT, 0, 0), imm1(4)});
    a.op(BREAKC, {sel1(kT, 1, 0)}, kNZ);
    a.op(IMUL, {nullr(), xreg(true, 0, 0, kMx, 0, 0), sel1(kT, 0, 0), sel1(kT, 0, 0)});
    a.op(IADD, {dreg(kT, 0, kMx), sel1(kT, 0, 0), imm1(1)});
    a.op(ENDLOOP);
    a.op(IADD, {dreg(kT, 2, kMx), xreg(false, 0, 1, 0), xreg(false, 0, 3, 0)});
    a.op(MOV, {dreg(kT, 0, kMz), sel1(kV, 1, 0)});
    a.op(MOV, {dreg(kT, 2, kMy), xreg(false, 0, 0, 0, 0, 2)});
    a.op(MOV, {dreg(kT, 0, kMx | kMy), imm4(0, 0, 0, 0)});
    a.op(LOOP);
    a.op(ILT, {dreg(kT, 1, kMx), sel1(kT, 0, 0), sel1(kV, 1, 0)});
    a.op(BREAKC, {sel1(kT, 1, 0)});
    a.op(AND, {dreg(kT, 1, kMy), sel1(kT, 0, 0), imm1(1)});
    a.op(IADD, {dreg(kT, 0, kMx), sel1(kT, 0, 0), imm1(1)});
    a.op(CONTINUEC, {sel1(kT, 1, 1)}, kNZ);
    a.op(IADD, {dreg(kT, 0, kMy), sel1(kT, 0, 1), sel1(kT, 0, 0)});
    a.op(ENDLOOP);
    a.op(IF, {sel1(kT, 0, 1)});
    a.op(MOV, {dreg(kT, 2, kMz), imm1(~0u)});
    a.op(ELSE);
    a.op(MOV, {dreg(kT, 2, kMz), sel1(kT, 0, 1)});
    a.op(ENDIF);
    a.op(MOV, {dreg(kO, 0), sreg(kT, 2)});
    a.op(RET);
    Module m;
    if (!decode(a.done(), m)) {
        CHECK(false);
        return;
    }
    CHECK(m.arrays.size() == 1 && m.arrays[0].len == 4);
    const uint32_t v1 = find_io(m.inputs, Sem::kGeneric, 1), o0 = find_io(m.outputs, Sem::kColor, 0);
    Runner r(m);
    if (!r.p || v1 == ~0u || o0 == ~0u) {
        CHECK(false);
        return;
    }
    const uint32_t n[4] = {0, 1, 5, 3}, sum[4] = {~0u, 1, 9, 4};
    for (uint32_t l = 0; l < 4; ++l) r.in(v1, l, n[l], 0, 0, 0);
    CHECK(r.mc.run(0xf, true) == 0xf);
    for (uint32_t l = 0; l < 4; ++l) {
        CHECK(r.out(o0, 0, l) == 10);
        if (n[l] < 4) CHECK(r.out(o0, 1, l) == n[l] * n[l]);
        CHECK(r.out(o0, 2, l) == sum[l]);
    }
}

// ---- PS: discard, SV_Position w, front face in .y next to a generic .x, depth output
static void test_ps_sysval() {
    Asm a(true);
    a.input_ps_siv(kNoPersp, 0, kMall, kPos);
    a.input_ps_sgv(1, kMy, kFace);
    a.input_ps(kConstant, 1, kMx);
    a.output(0, kMall);
    a.output(1, kMall);
    a.output_depth();
    a.op(DISCARD, {sel1(kV, 1, 0)}, kNZ);
    a.op(MOV, {dreg(kO, 0), sreg(kV, 0)});
    a.op(MOV, {dreg(kO, 1, kMx | kMy), sreg(kV, 1, "yx")});
    a.op(MOV, {{1u | kODepth << 12}, sel1(kV, 0, 2)}, kSat);
    a.op(RET);
    Module m;
    if (!decode(a.done(), m)) {
        CHECK(false);
        return;
    }
    const uint32_t fc = find_io(m.inputs, Sem::kFragCoord, 0), ff = find_io(m.inputs, Sem::kFrontFace, 0);
    const uint32_t v1 = find_io(m.inputs, Sem::kGeneric, 1), o0 = find_io(m.outputs, Sem::kColor, 0);
    const uint32_t o1 = find_io(m.outputs, Sem::kColor, 1), od = find_io(m.outputs, Sem::kDepth, 0);
    if (fc == ~0u || ff == ~0u || v1 == ~0u || o0 == ~0u || o1 == ~0u || od == ~0u) {
        CHECK(false);
        return;
    }
    CHECK(m.inputs[ff].interp == Interp::kFlat && m.inputs[fc].mask == 0xf);
    Runner r(m);
    if (!r.p) {
        CHECK(false);
        return;
    }
    for (uint32_t l = 0; l < 4; ++l) {
        r.in(fc, l, fb(0.5f + (l & 1)), fb(0.5f + (l >> 1)), fb(0.25f * l), fb(0.5f));
        r.in(ff, l, l & 1 ? 0 : ~0u, 0, 0, 0);
        r.in(v1, l, l == 1, 0, 0, 0);
    }
    CHECK(r.mc.run(0xf, true) == 0xd);
    for (uint32_t l : {0u, 2u, 3u}) {
        CHECK(r.outf(o0, 0, l) == 0.5f + (l & 1) && r.outf(o0, 1, l) == 0.5f + (l >> 1) &&
              r.outf(o0, 2, l) == 0.25f * l);
        CHECK(r.outf(o0, 3, l) == 2.0f); // D3D: clip w, IR: 1 / w
        CHECK(r.out(o1, 0, l) == (l & 1 ? 0 : ~0u) && r.out(o1, 1, l) == 0);
        CHECK(r.outf(od, 0, l) == std::fmin(0.25f * l, 1.0f));
    }
}

// ---- VS: relative constant buffer index with D3D10 out-of-range 0
static void test_cb_rel() {
    Asm a(false);
    a.cbuf(1, 3);
    a.input(0, kMx);
    a.output(0, kMall);
    a.temps(1);
    a.op(MOV, {dreg(kT, 0, kMx), sel1(kV, 0, 0)});
    a.op(MOV, {dreg(kO, 0), cb_rel(1, 1, 0, 0, "yxzw")});
    a.op(RET);
    Module m;
    if (!decode(a.done(), m)) {
        CHECK(false);
        return;
    }
    CHECK(count_op(m, Op::kULt) == 1);
    Runner r(m);
    if (!r.p) {
        CHECK(false);
        return;
    }
    float c[12];
    for (int k = 0; k < 12; ++k) c[k] = 10.0f * (k / 4) + (k % 4) + 1;
    r.mc.set_cbuf(1, reinterpret_cast<const uint8_t*>(c), sizeof(c));
    const int32_t idx[4] = {-1, 0, 1, 2};
    for (uint32_t l = 0; l < 4; ++l) r.in(0, l, static_cast<uint32_t>(idx[l]), 0, 0, 0);
    r.mc.run(0xf, false);
    for (uint32_t l = 0; l < 4; ++l) {
        const int e = idx[l] + 1;
        const float x = e < 3 ? 10.0f * e + 2 : 0, y = e < 3 ? 10.0f * e + 1 : 0, w = e < 3 ? 10.0f * e + 4 : 0;
        CHECK(r.outf(0, 0, l) == x && r.outf(0, 1, l) == y && r.outf(0, 3, l) == w);
    }
}

// ---- sampling: IR ops, units, targets and operand layout seen by a fake texture unit
struct TexRec {
    Op op;
    uint8_t unit;
    TexTarget target;
    uint32_t s[3][4];
    int8_t off[3];
};
static std::vector<TexRec> g_tex;

static void fake_tex(void*, const ip::TexReq& q) {
    TexRec t{q.op, q.unit, q.target, {}, {}};
    for (int k = 0; k < 3; ++k)
        for (int c = 0; c < 4; ++c) t.s[k][c] = q.src[k] ? q.src[k]->v[c][0] : 0;
    if (q.offset) memcpy(t.off, q.offset, 3);
    for (uint32_t l = 0; l < ip::kLanes; ++l) {
        uint32_t v[4];
        if (q.op == Op::kTxs) {
            const uint32_t lod = q.src[0]->v[0][l];
            const bool arr = q.target == TexTarget::k2DArray || q.target == TexTarget::kShadow2DArray;
            if (lod < 7)
                v[0] = 64 >> lod, v[1] = 32 >> lod, v[2] = arr ? 6 : 0, v[3] = 7;
            else
                v[0] = v[1] = v[2] = v[3] = 0xdeadbeefu; // undefined in the IR
        } else {
            const uint32_t id = q.unit * 100u + static_cast<uint32_t>(g_tex.size());
            if (q.ret == TexRet::kFloat)
                v[0] = fb(float(id)), v[1] = fb(1), v[2] = fb(2), v[3] = fb(3);
            else
                v[0] = id, v[1] = 1, v[2] = 2, v[3] = 3;
        }
        for (int c = 0; c < 4; ++c) q.dst->v[c][l] = v[c];
    }
    g_tex.push_back(t);
}

static void test_sampling() {
    Asm a(true, 1);
    a.resource(0, 3, 5); // 2D float
    a.sampler(0, 0);
    a.resource(1, 8, 5); // 2D array
    a.sampler(1, 1);
    a.resource(2, 1, 4); // buffer uint
    a.resource(3, 4, 5); // 2D MS
    a.resource(4, 6, 5); // cube
    a.sampler(4, 1);
    a.resource(5, 10, 5); // cube array
    a.sampler(5, 1);
    a.input_ps(kLinear, 1, kMall);
    for (uint32_t k = 0; k <= 10; ++k) a.output(k, kMall);
    a.op(SAMPLE, {dreg(kO, 0), sreg(kV, 1, "xyxx"), res(0, "zyxw"), smp(0)}, 0, offsets(1, -2, 0));
    a.op(SAMPLE_B, {dreg(kO, 1), sreg(kV, 1, "xyxx"), res(0), smp(0), sel1(kV, 1, 3)});
    a.op(SAMPLE_L, {dreg(kO, 2), sreg(kV, 1, "xyxx"), res(0), smp(0), immf(1.5f)});
    a.op(SAMPLE_D, {dreg(kO, 3), sreg(kV, 1, "xyxx"), res(0), smp(0), sreg(kV, 1, "zwzz"), sreg(kV, 1, "wzww")});
    a.op(SAMPLE_C, {dreg(kO, 4, kMx), sreg(kV, 1, "xyzx"), res(1, "xxxx"), smp(1), sel1(kV, 1, 3)});
    a.op(SAMPLE_C_LZ, {dreg(kO, 4, kMy), sreg(kV, 1, "xyzx"), res(4, "xxxx"), smp(4), sel1(kV, 1, 3)});
    a.op(SAMPLE_C_LZ, {dreg(kO, 4, kMz), sreg(kV, 1), res(5, "xxxx"), smp(5), immf(0.25f)});
    a.op(LD, {dreg(kO, 5), imm4(5, 6, 0, 2), res(0)}, 0, offsets(-1, 3, 0));
    a.op(LD, {dreg(kO, 6), imm4(9, 0, 0, 0), res(2, "xxxx")});
    a.op(LD_MS, {dreg(kO, 7), imm4(1, 2, 0, 0), res(3), imm1(3)});
    a.op(RESINFO, {dreg(kO, 8), imm1(1), res(1)});
    a.op(RESINFO, {dreg(kO, 9), imm1(9), res(1)}, 2u << 11);
    a.op(RESINFO, {dreg(kO, 10), imm1(0), res(0, "xyzw")}, 1u << 11);
    a.op(RET);
    Module m;
    if (!decode(a.done(), m)) {
        CHECK(false);
        return;
    }
    CHECK(m.samplers.size() == 6 && count_op(m, Op::kTxs) == 6);
    for (const Sampler& s : m.samplers) {
        const TexTarget want[] = {TexTarget::k2D,   TexTarget::kShadow2DArray, TexTarget::kBuffer,
                                  TexTarget::k2DMS, TexTarget::kShadowCube,    TexTarget::kShadowCubeArray};
        CHECK(s.unit < 6 && s.target == want[s.unit] && s.ret == (s.unit == 2 ? TexRet::kUint : TexRet::kFloat));
    }
    Runner r(m);
    if (!r.p) {
        CHECK(false);
        return;
    }
    r.mc.set_tex(fake_tex, nullptr);
    const float v[4] = {0.25f, 0.75f, 2.0f, 0.5f};
    for (uint32_t l = 0; l < 4; ++l) r.in(0, l, fb(v[0]), fb(v[1]), fb(v[2]), fb(v[3]));
    g_tex.clear();
    CHECK(r.mc.run(0xf, true) == 0xf);
    CHECK(g_tex.size() == 16);
    if (g_tex.size() != 16) return;
    auto f = [](uint32_t u) { return bf(u); };
    const TexRec* t = g_tex.data();
    CHECK(t[0].op == Op::kTex && t[0].unit == 0 && t[0].target == TexTarget::k2D && f(t[0].s[0][0]) == v[0] &&
          f(t[0].s[0][1]) == v[1]);
    CHECK(t[0].off[0] == 1 && t[0].off[1] == -2 && t[0].off[2] == 0);
    CHECK(r.outf(0, 0, 0) == 2 && r.outf(0, 1, 0) == 1 && r.outf(0, 2, 0) == 0 && r.outf(0, 3, 0) == 3);
    CHECK(t[1].op == Op::kTxb && f(t[1].s[1][0]) == v[3] && r.outf(1, 0, 0) == 1);
    CHECK(t[2].op == Op::kTxl && f(t[2].s[1][0]) == 1.5f);
    CHECK(t[3].op == Op::kTxd && f(t[3].s[1][0]) == v[2] && f(t[3].s[1][1]) == v[3] && f(t[3].s[2][0]) == v[3] &&
          f(t[3].s[2][1]) == v[2]);
    CHECK(t[4].op == Op::kTex && t[4].unit == 1 && t[4].target == TexTarget::kShadow2DArray);
    CHECK(f(t[4].s[0][0]) == v[0] && f(t[4].s[0][1]) == v[1] && f(t[4].s[0][2]) == v[2] && f(t[4].s[0][3]) == v[3]);
    CHECK(t[5].op == Op::kTxl && t[5].target == TexTarget::kShadowCube && f(t[5].s[0][2]) == v[2] &&
          f(t[5].s[0][3]) == v[3] && t[5].s[1][0] == 0);
    CHECK(t[6].op == Op::kTxl && t[6].target == TexTarget::kShadowCubeArray && f(t[6].s[0][3]) == v[3]);
    CHECK(t[6].s[1][0] == 0 && f(t[6].s[1][1]) == 0.25f);
    CHECK(r.outf(4, 0, 0) == 104 && r.outf(4, 1, 0) == 405 && r.outf(4, 2, 0) == 506);
    CHECK(t[7].op == Op::kTxf && t[7].unit == 0 && t[7].s[0][0] == 5 && t[7].s[0][1] == 6 && t[7].s[1][0] == 2);
    CHECK(t[7].off[0] == -1 && t[7].off[1] == 3 && r.outf(5, 0, 0) == 7);
    CHECK(t[8].op == Op::kTxf && t[8].target == TexTarget::kBuffer && t[8].s[0][0] == 9 && t[8].s[1][0] == 0);
    CHECK(r.out(6, 0, 0) == 208 && r.out(6, 3, 0) == 208);
    CHECK(t[9].op == Op::kTxf && t[9].target == TexTarget::k2DMS && t[9].s[0][1] == 2 && t[9].s[1][0] == 3 &&
          r.outf(7, 0, 0) == 309);
    CHECK(r.outf(8, 0, 0) == 32 && r.outf(8, 1, 0) == 16 && r.outf(8, 2, 0) == 6 && r.outf(8, 3, 0) == 7);
    CHECK(r.out(9, 0, 0) == 0 && r.out(9, 1, 0) == 0 && r.out(9, 2, 0) == 0 && r.out(9, 3, 0) == 7);
    CHECK(r.outf(10, 0, 0) == 1.0f / 64 && r.outf(10, 1, 0) == 1.0f / 32 && r.outf(10, 3, 0) == 7);

    // sample_b clamps its bias to [-16, 15.99]
    Asm b(true);
    b.resource(0, 3, 5);
    b.sampler(0, 0);
    b.input_ps(kLinear, 1, kMall);
    b.output(0, kMall);
    b.op(SAMPLE_B, {dreg(kO, 0), sreg(kV, 1), res(0), smp(0), immf(20.0f)});
    b.op(SAMPLE_B, {dreg(kO, 0), sreg(kV, 1), res(0), smp(0), sel1(kV, 1, 0)});
    Module mb;
    if (!decode(b.done(), mb)) {
        CHECK(false);
        return;
    }
    Runner rb(mb);
    if (!rb.p) {
        CHECK(false);
        return;
    }
    rb.mc.set_tex(fake_tex, nullptr);
    for (uint32_t l = 0; l < 4; ++l) rb.in(0, l, fb(-30.0f), 0, 0, 0);
    g_tex.clear();
    rb.mc.run(0xf, true);
    CHECK(g_tex.size() == 2 && bf(g_tex[0].s[1][0]) == 15.99f && bf(g_tex[1].s[1][0]) == -16.0f);
}

// ---- malformed and rejected streams, then mutation fuzzing under the sanitizers
// ---- GS: a triangle's vertices with vPrim, then vertex 2 again through a relative vertex index
static Toks gs_prog(uint32_t in_prim = 3, uint32_t max_out = 4) {
    Asm a(false);
    a.t[0] = 2u << 16 | 4u << 4;
    a.op(93, {}, in_prim << 11);   // triangle
    a.op(92, {}, 5u << 11);        // triangle strip
    if (max_out) a.op(94, {{max_out}});
    a.op(97, {gsin(true, 3, 0, kMall), {kPos}});
    a.op(95, {gsin(true, 3, 1, kMx | kMy)});
    a.op(95, {{11u << 12}});       // vPrim
    a.output_siv(0, kMall, kPos);
    a.output(1, kMx | kMy);
    a.op(102, {dreg(kO, 2, kMx), {7}}); // SV_PrimitiveID
    a.temps(1);
    for (uint32_t v = 0; v < 3; ++v) {
        a.op(MOV, {dreg(kO, 0), gsin(false, v, 0, sw("xyzw"))});
        a.op(MOV, {dreg(kO, 1, kMx | kMy), gsin(false, v, 1, sw("yxxx"))});
        a.op(MOV, {dreg(kO, 2, kMx), vprim()});
        a.op(EMIT);
    }
    a.op(CUT);
    a.op(MOV, {dreg(kT, 0, kMx), imm1(2)});
    a.op(MOV, {dreg(kO, 0), gsin(false, 0, 0, sw("xyzw"), 0, 0)});
    a.op(MOV, {dreg(kO, 1, kMx | kMy), gsin(false, 0, 1, sw("xyxx"), 0, 0)});
    a.op(MOV, {dreg(kO, 2, kMx), vprim()});
    a.op(EMITTHENCUT);
    a.op(RET);
    return a.done();
}

struct GsRec {
    Runner* r;
    std::vector<std::vector<float>> verts;
    uint32_t ends = 0;
};

static void test_gs() {
    const Toks t = gs_prog();
    Module m;
    CHECK(decode(t, m));
    CHECK(m.stage == Stage::kGeometry && m.gs_in == GsPrim::kTriangles && m.gs_out == GsPrim::kTriangles);
    CHECK(m.gs_max_vertices == 4);
    CHECK(count_op(m, Op::kEmit) == 4 && count_op(m, Op::kEndPrim) == 2);
    const uint32_t ipos = find_io(m.inputs, Sem::kPosition, 0), iprim = find_io(m.inputs, Sem::kPrimitiveId, 0);
    const uint32_t opos = find_io(m.outputs, Sem::kPosition, 0), oprim = find_io(m.outputs, Sem::kPrimitiveId, 0);
    uint32_t igen = ~0u, ogen = ~0u;
    for (uint32_t i = 0; i < m.inputs.size(); ++i) igen = m.inputs[i].sem == Sem::kGeneric ? i : igen;
    for (uint32_t i = 0; i < m.outputs.size(); ++i) ogen = m.outputs[i].sem == Sem::kGeneric ? i : ogen;
    CHECK(ipos != ~0u && iprim != ~0u && opos != ~0u && oprim != ~0u && igen != ~0u && ogen != ~0u);
    if (ipos == ~0u || iprim == ~0u || opos == ~0u || oprim == ~0u || igen == ~0u || ogen == ~0u) return;
    Runner r(m);
    CHECK(r.p != nullptr);
    if (!r.p) return;
    GsRec rec{&r, {}, 0};
    r.mc.set_emit([](void* u, uint32_t lanes, bool end, uint32_t stream) {
        GsRec& g = *static_cast<GsRec*>(u);
        if (!(lanes & 1) || stream) return;
        if (end) { ++g.ends; return; }
        std::vector<float> v;
        for (uint32_t o = 0; o < 3; ++o)
            for (uint32_t c = 0; c < 4; ++c) v.push_back(g.r->outf(o, c, 0));
        g.verts.push_back(v);
    }, &rec);
    for (uint32_t v = 0; v < 3; ++v)
        for (uint32_t c = 0; c < 4; ++c) {
            r.mc.in(ipos, v)->v[c][0] = fb(static_cast<float>(10 * v + c));
            r.mc.in(igen, v)->v[c][0] = fb(static_cast<float>(100 * v + c));
            r.mc.in(iprim, v)->v[c][0] = 77;
        }
    r.mc.run(1, false);
    CHECK(rec.verts.size() == 4 && rec.ends == 2);
    if (rec.verts.size() != 4) return;
    for (uint32_t k = 0; k < 4; ++k) {
        const uint32_t v = k < 3 ? k : 2;
        const std::vector<float>& o = rec.verts[k];
        CHECK(o[4 * opos] == 10.0f * v && o[4 * opos + 3] == 10.0f * v + 3);
        CHECK(o[4 * ogen] == 100.0f * v + (k < 3 ? 1 : 0) && o[4 * ogen + 1] == 100.0f * v + (k < 3 ? 0 : 1));
        uint32_t pid;
        memcpy(&pid, &o[4 * oprim], 4);
        CHECK(pid == 77);
    }

    // Rejected: a vertex count other than the primitive's, no vertex limit, emits outside a GS
    auto rej = [](const Toks& x) {
        Module mm;
        return sm4::decode(x.data(), x.size(), mm) != nullptr;
    };
    Toks bad = gs_prog(2); // lines with v[3][]
    CHECK(rej(bad));
    Module nm;
    const Toks nolim = gs_prog(3, 0);
    const char* ne = sm4::decode(nolim.data(), nolim.size(), nm);
    CHECK(ne && strstr(ne, "vertex limit"));
    Asm ps(true);
    ps.output(0, kMall);
    ps.op(EMIT);
    ps.op(RET);
    CHECK(rej(ps.done()));
    Asm st(false);
    st.t[0] = 2u << 16 | 4u << 4;
    st.op(93, {}, 1u << 11), st.op(92, {}, 1u << 11), st.op(94, {{1}});
    st.op(EMIT_STREAM, {{16u << 12 | 1u << 20, 1}});
    st.op(RET);
    const Toks stt = st.done();
    Module sm;
    CHECK(decode(stt, sm) && count_op(sm, Op::kEmit) == 1);
    for (const Inst& in : sm.code) CHECK(in.op != Op::kEmit || in.unit == 1);
}

static Toks small_ps() {
    Asm a(true);
    a.resource(0, 3, 5);
    a.sampler(0, 0);
    a.sampler(1, 0);
    a.input_ps(kLinear, 1, kMall);
    a.output(0, kMall);
    a.temps(1);
    a.op(SAMPLE, {dreg(kO, 0), sreg(kV, 1), res(0), smp(0)});
    a.op(RET);
    return a.done();
}

static bool rejects(const Toks& t, size_t n, const char* needle = nullptr) {
    Module m;
    const char* e = sm4::decode(t.data(), n, m);
    if (e && needle && !strstr(e, needle)) printf("unexpected error text: %s\n", e);
    return e && (!needle || strstr(e, needle));
}

static void test_malformed(const std::vector<Toks>& good) {
    Module m;
    CHECK(sm4::decode(nullptr, 0, m) != nullptr);
    const Toks p = small_ps();
    CHECK(!rejects(p, p.size()));
    CHECK(rejects(p, p.size() - 3, "truncated"));
    Toks t = p;
    t[1] = 1;
    CHECK(rejects(t, t.size(), "length"));
    t[1] = static_cast<uint32_t>(t.size() + 5);
    CHECK(rejects(t, t.size(), "truncated"));
    t = p;
    t[0] = 3u << 16 | 4u << 4; // hull shader
    CHECK(rejects(t, t.size(), "program type"));
    t[0] = 2u << 16 | 4u << 4; // a pixel shader's declarations in a geometry shader
    CHECK(rejects(t, t.size(), "not a vertex shader declaration"));
    t[0] = 5u << 4;
    CHECK(rejects(t, t.size(), "shader model"));
    {
        Asm a(true);
        a.op(CALL, {{0xa000u | 1u << 20, 0}}); // call l0
        CHECK(rejects(a.done(), a.t.size(), "call"));
    }
    {
        Asm a(true);
        a.op(1999);
        CHECK(rejects(a.done(), a.t.size(), "1999"));
    }
    t = p;
    t[t.size() - 1] = RET; // ret with length 0
    CHECK(rejects(t, t.size(), "length 0"));
    t = p;
    t[t.size() - 1] = RET | 9u << 24;
    CHECK(rejects(t, t.size(), "truncated"));
    {
        Asm a(true);
        a.input_ps(kLinear, 1, kMall);
        a.output(0, kMall);
        a.op(MOV, {dreg(kO, 0), sreg(kV, 1)});
        a.t[a.t.size() - 6] = (a.t[a.t.size() - 6] & ~(127u << 24)) | 4u << 24; // operands longer than the instruction
        Toks d = a.done();
        CHECK(rejects(d, d.size()));
    }
    {
        Asm a(true);
        a.resource(0, 3, 5);
        a.sampler(0, 0);
        a.sampler(1, 0);
        a.input_ps(kLinear, 1, kMall);
        a.output(0, kMall);
        a.op(SAMPLE, {dreg(kO, 0), sreg(kV, 1), res(0), smp(1)});
        Toks d = a.done();
        CHECK(rejects(d, d.size(), "differ"));
    }
    {
        Asm a(false);
        a.resource(0, 3, 5);
        a.sampler(0, 0);
        a.input(0, kMall);
        a.output_siv(0, kMall, kPos);
        a.op(SAMPLE, {dreg(kO, 0), sreg(kV, 0), res(0), smp(0)});
        Toks d = a.done();
        CHECK(rejects(d, d.size(), "pixel shader"));
    }
    {
        Asm a(true);
        a.output(0, kMall);
        a.temps(1);
        a.op(MOV, {dreg(kO, 0), sreg(kT, 3)}); // beyond dcl_temps
        Toks d = a.done();
        CHECK(rejects(d, d.size(), "dcl_temps"));
    }
    {
        Asm a(true);
        a.output(0, kMall);
        a.temps(1);
        a.op(IF, {sel1(kT, 0, 0)}, kNZ); // unterminated if: IR validation
        Toks d = a.done();
        CHECK(rejects(d, d.size()));
    }
    // Mutations must never crash; accepted ones are valid IR and run if loop free
    std::mt19937 rng(1);
    uint32_t accepted = 0, total = 0;
    for (const Toks& g : good) {
        for (int it = 0; it < 4000; ++it) {
            Toks f = g;
            const int muts = 1 + static_cast<int>(rng() % 4);
            for (int k = 0; k < muts; ++k) {
                const size_t i = rng() % f.size();
                switch (rng() % 4) {
                case 0: f[i] ^= 1u << (rng() % 32); break;
                case 1: f[i] = rng(); break;
                case 2: f[i] = rng() % 16; break;
                default: f.resize(1 + rng() % f.size()); break;
                }
            }
            const size_t n = rng() % 8 ? f.size() : rng() % (f.size() + 1);
            Module mm;
            ++total;
            if (sm4::decode(f.data(), n, mm)) continue;
            ++accepted;
            const char* err = nullptr;
            CHECK(validate(mm, &err));
            if (count_op(mm, Op::kLoop)) continue;
            Runner r(mm);
            CHECK(r.p);
            if (!r.p) continue;
            r.mc.set_tex(fake_tex, nullptr);
            g_tex.clear();
            r.mc.run(0xf, mm.stage == Stage::kFragment);
        }
    }
    printf("fuzz: %u of %u mutated streams accepted\n", accepted, total);
}

int main() {
    test_vs();
    test_ps_int();
    test_ps_loop();
    test_ps_sysval();
    test_cb_rel();
    test_sampling();
    test_gs();
    // Collect the programs above for the mutation fuzzer
    std::vector<Toks> good = {small_ps(), gs_prog()};
    {
        Asm a(false);
        a.cbuf(0, 2);
        a.input(0, kMall);
        a.input_sgv(1, kMz, kVid);
        a.output_siv(0, kMall, kPos);
        a.output(1, kMx);
        a.output_siv(1, kMy | kMz, kClip);
        a.temps(2);
        a.xtemp(0, 3, 4);
        a.op(MOV, {dreg(kT, 0, kMx), sel1(kV, 1, 2)});
        a.op(MOV, {xreg(true, 0, 1, kMall, 0, 0), cb_rel(0, 0, 0, 0)});
        a.op(MAD, {dreg(kO, 0), sreg(kV, 0, "wzyx", kNeg), cb(0, 1, "xxyy"), xreg(false, 0, 2, 1)}, kSat);
        a.op(UDIV, {dreg(kO, 1, kMx), nullr(), sel1(kT, 0, 0), imm1(0)});
        a.op(FTOU, {dreg(kT, 1), sreg(kV, 0, "xyzw", kAbs)});
        a.op(MOV, {dreg(kO, 1, kMy | kMz), sreg(kT, 1, "xxyy")});
        a.op(RET);
        good.push_back(a.done());
    }
    {
        Asm a(true, 1);
        a.resource(1, 8, 5);
        a.sampler(1, 1);
        a.resource(2, 9, 3);
        a.input_ps(kLinear, 0, kMall);
        a.input_ps_sgv(1, kMx, kFace);
        a.output(0, kMall);
        a.temps(2);
        a.op(SAMPLE_C, {dreg(kT, 0), sreg(kV, 0), res(1, "wzyx"), smp(1), sel1(kV, 0, 3)}, 0, offsets(1, 1, 0));
        a.op(LD_MS, {dreg(kT, 1), imm4(1, 2, 3, 0), res(2), imm1(1)});
        a.op(RESINFO, {dreg(kT, 1, kMx | kMy), sel1(kT, 1, 0), res(1, "yxzw")}, 1u << 11);
        a.op(MOVC, {dreg(kO, 0), sel1(kV, 1, 0), sreg(kT, 0), sreg(kT, 1)});
        a.op(DISCARD, {sel1(kT, 0, 1)});
        a.op(RET);
        good.push_back(a.done());
    }
    for (const Toks& g : good) {
        Module m;
        CHECK(decode(g, m));
    }
    test_malformed(good);
    printf("sm4_decode_test: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
