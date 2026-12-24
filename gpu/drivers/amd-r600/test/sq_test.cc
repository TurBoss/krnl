// Unit tests of the R600/R700 shader core model with programs hand-encoded from the ISA tables
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "sq.h"

using namespace emu::r600;

namespace {

uint32_t fu(float f) { return std::bit_cast<uint32_t>(f); }
float uf(uint32_t u) { return std::bit_cast<float>(u); }

int checks = 0, failed = 0;
std::string ctx;

void check(bool ok, const std::string& what)
{
    ++checks;
    if (!ok) {
        ++failed;
        printf("FAIL: %s: %s\n", ctx.c_str(), what.c_str());
    }
}

void near(float got, float want, const std::string& what, float eps = 1e-5f)
{
    bool ok = std::fabs(got - want) <= eps * std::max(1.0f, std::fabs(want));
    if (!ok)
        what.empty() ? (void)0 : (void)printf("      got %.7g want %.7g\n", got, want);
    check(ok, what);
}

// ---------------------------------------------------------------- encoders (ISA chapter 10)
enum Op2 : uint32_t {
    ADD = 0, MUL = 1, MUL_IEEE = 2, MAX = 3, SETGT = 9, FRACT = 16, FLOOR = 20, MOVA_INT = 24, MOV = 25, NOP = 26,
    PRED_SETGT = 33, PRED_SETGT_INT = 67, PRED_SETGE_INT = 68, KILLGT = 45, AND_INT = 48, ADD_INT = 52, SUB_INT = 53,
    SETGT_INT = 59, DOT4 = 80, CUBE = 82, RECIP_IEEE = 102, SQRT_IEEE = 106, FLT_TO_INT = 107, INT_TO_FLT = 108,
    SIN = 110, COS = 111, LSHR_INT = 113, MULLO_INT = 115,
};
enum Op3 : uint32_t { MULADD = 16, CNDE = 24, CNDE_INT = 28 };
enum Cf : uint32_t {
    CF_NOP = 0, CF_TEX = 1, CF_VTX = 2, CF_LOOP_END = 5, CF_LOOP_START_DX10 = 6, CF_LOOP_BREAK = 9, CF_JUMP = 10,
    CF_ELSE = 13, CF_POP = 14, CF_CALL = 18, CF_CALL_FS = 19, CF_RETURN = 20, CF_LOOP_START = 4,
};
enum CfAlu : uint32_t { ALU = 8, ALU_PUSH_BEFORE = 9, ALU_POP_AFTER = 10, ALU_BREAK = 14 };
enum : uint32_t { EXPORT = 39, EXPORT_DONE = 40, PIXEL = 0, POS = 1, PARAM = 2 };

struct S {
    uint32_t sel = 0, chan = 0;
    bool neg = false, abs = false, rel = false;
};
S R(uint32_t r, uint32_t c) { return {r, c}; }
S C(uint32_t k, uint32_t c) { return {256 + k, c}; }
S L(uint32_t c) { return {253, c}; }
S PV(uint32_t c) { return {254, c}; }
S PS() { return {255, 0}; }
S K(uint32_t sel) { return {sel, 0}; }  // inline constants 248..252

struct A {
    uint32_t op = MOV;
    bool op3 = false;
    S s0{}, s1{}, s2{};
    uint32_t dst = 0, elem = 0;
    bool wm = true;
    uint32_t bs = 0;
    bool uem = false, up = false;
    uint32_t im = 0;
    bool drel = false, clamp = false;
    uint32_t omod = 0, ps = 0;
};

void alu(Family f, std::vector<uint32_t>& out, const A& a, bool last)
{
    uint32_t w0 = a.s0.sel | a.s0.rel << 9 | a.s0.chan << 10 | a.s0.neg << 12 | a.s1.sel << 13 | a.s1.rel << 22 |
              a.s1.chan << 23 | a.s1.neg << 25 | a.im << 26 | a.ps << 29 | uint32_t(last) << 31;
    uint32_t w1 = a.bs << 18 | a.dst << 21 | a.drel << 28 | a.elem << 29 | uint32_t(a.clamp) << 31;
    if (a.op3) {
        w1 |= a.s2.sel | a.s2.rel << 9 | a.s2.chan << 10 | a.s2.neg << 12 | a.op << 13;
    } else {
        w1 |= a.s0.abs | a.s1.abs << 1 | a.uem << 2 | a.up << 3 | a.wm << 4;
        w1 |= f == Family::kR700 ? (a.omod << 5 | a.op << 7) : (a.omod << 6 | a.op << 8);
    }
    out.push_back(w0);
    out.push_back(w1);
}

// One instruction group plus its literal dwords (padded to a 64-bit slot)
void grp(Family f, std::vector<uint32_t>& out, const std::vector<A>& g, std::vector<uint32_t> lit = {})
{
    for (size_t i = 0; i < g.size(); ++i)
        alu(f, out, g[i], i + 1 == g.size());
    if (lit.size() % 2)
        lit.push_back(0);
    out.insert(out.end(), lit.begin(), lit.end());
}

struct T {
    uint32_t op = 16, res = 0, samp = 0, src = 0, dst = 0;
    uint32_t ssel[4] = {0, 1, 2, 3}, dsel[4] = {0, 1, 2, 3};
    bool norm = true;
    int ox = 0, oy = 0;
    int bias = 0;
};

void tex(std::vector<uint32_t>& out, const T& t)
{
    uint32_t ct = t.norm ? 0xfu : 0u;
    out.push_back(t.op | t.res << 8 | t.src << 16);
    out.push_back(t.dst | t.dsel[0] << 9 | t.dsel[1] << 12 | t.dsel[2] << 15 | t.dsel[3] << 18 |
              (uint32_t(t.bias) & 0x7f) << 21 | ct << 28);
    out.push_back((uint32_t(t.ox) & 31) | (uint32_t(t.oy) & 31) << 5 | t.samp << 15 | t.ssel[0] << 20 |
              t.ssel[1] << 23 | t.ssel[2] << 26 | t.ssel[3] << 29);
    out.push_back(0);
}

struct V {
    uint32_t buf = 0, src = 0, ssel = 0, dst = 0, fmt = 35, num = 0, offset = 0, ft = 0;
    uint32_t dsel[4] = {0, 1, 2, 3};
    bool sgn = false;
    uint32_t endian = 0;
};

void vtx(std::vector<uint32_t>& out, const V& v)
{
    out.push_back(0 | v.ft << 5 | v.buf << 8 | v.src << 16 | v.ssel << 24 | 15u << 26);
    out.push_back(v.dst | v.dsel[0] << 9 | v.dsel[1] << 12 | v.dsel[2] << 15 | v.dsel[3] << 18 | v.fmt << 22 |
              v.num << 28 | uint32_t(v.sgn) << 30);
    out.push_back(v.offset | v.endian << 16 | 1u << 19);
    out.push_back(0);
}

// Program image: CF words at the start, clauses from byte 0x400
struct Prog {
    Family f;
    std::vector<uint32_t> cf, cl;
    explicit Prog(Family fam) : f(fam) {}
    uint32_t idx() const { return uint32_t(cf.size() / 2); }
    uint32_t clause(const std::vector<uint32_t>& w)
    {
        while (cl.size() % 4)
            cl.push_back(0);
        uint32_t addr = uint32_t((0x400 + cl.size() * 4) / 8);
        cl.insert(cl.end(), w.begin(), w.end());
        return addr;
    }
    uint32_t raw(uint32_t w0, uint32_t w1)
    {
        cf.push_back(w0);
        cf.push_back(w1);
        return idx() - 1;
    }
    uint32_t cfw(uint32_t inst, uint32_t addr = 0, uint32_t count = 1, uint32_t pop = 0, bool eop = false,
        uint32_t cond = 0, uint32_t cf_const = 0, bool wqm = false, uint32_t call_count = 0)
    {
        uint32_t c = count - 1;
        uint32_t w1 = pop | cf_const << 3 | cond << 8 | (c & 7) << 10 | call_count << 13 |
                  (f == Family::kR700 ? (c >> 3) << 19 : 0) | uint32_t(eop) << 21 | inst << 23 |
                  uint32_t(wqm) << 30 | 1u << 31;
        return raw(addr, w1);
    }
    uint32_t alu_cf(uint32_t inst, const std::vector<uint32_t>& body, uint32_t km0 = 0, uint32_t kb0 = 0,
        uint32_t ka0 = 0)
    {
        uint32_t addr = clause(body);
        uint32_t slots = uint32_t(body.size() / 2);
        return raw(addr | kb0 << 22 | km0 << 30, ka0 << 2 | (slots - 1) << 18 | inst << 26 | 1u << 31);
    }
    uint32_t fetch_cf(uint32_t inst, const std::vector<uint32_t>& body)
    {
        return cfw(inst, clause(body), uint32_t(body.size() / 4));
    }
    uint32_t exp(uint32_t inst, uint32_t type, uint32_t base, uint32_t gpr, bool eop = false,
        uint32_t swz = 0x688 /* xyzw */, uint32_t burst = 1)
    {
        return raw(base | type << 13 | gpr << 15, swz | (burst - 1) << 17 | uint32_t(eop) << 21 | inst << 23 | 1u << 31);
    }
    void patch(uint32_t i, uint32_t addr) { cf[i * 2] = addr; }
    std::vector<uint32_t> image() const
    {
        std::vector<uint32_t> d = cf;
        d.resize(256, 0);
        d.insert(d.end(), cl.begin(), cl.end());
        return d;
    }
};

uint32_t swz(uint32_t x, uint32_t y, uint32_t z, uint32_t w) { return x | y << 3 | z << 6 | w << 9; }

// Resource words (R6xx 3D registers SQ_TEX_RESOURCE / SQ_VTX_CONSTANT / SQ_TEX_SAMPLER)
struct TexDesc {
    uint32_t dim = 1, mode = 0, tile_type = 0, pitch = 8, w = 8, h = 8, d = 1, fmt = 26;
    uint64_t base = 0, mip = 0;
    uint32_t num = 0, comp = 0, sel = 0x688 /* xyzw */, base_level = 0, last_level = 0;
};

void tex_res(uint32_t* r, const TexDesc& t)
{
    r[0] = t.dim | t.mode << 3 | t.tile_type << 7 | (t.pitch / 8 - 1) << 8 | (t.w - 1) << 19;
    r[1] = (t.h - 1) | (t.d - 1) << 13 | t.fmt << 26;
    r[2] = uint32_t(t.base >> 8);
    r[3] = uint32_t(t.mip >> 8);
    r[4] = t.comp * 0x55 | t.num << 8 | t.sel << 16 | t.base_level << 28;
    r[5] = t.last_level;
    r[6] = 2u << 30;
}

void vtx_res(uint32_t* r, uint64_t base, uint32_t size, uint32_t stride, bool clamp_nan = false)
{
    r[0] = uint32_t(base);
    r[1] = size - 1;
    r[2] = stride << 8 | uint32_t(clamp_nan) << 19;
    r[3] = r[4] = r[5] = 0;
    r[6] = 3u << 30;
}

void sampler(uint32_t* r, uint32_t clamp, uint32_t mag, uint32_t min, uint32_t mip, uint32_t border = 0,
    uint32_t cmp = 0, uint32_t max_lod = 15 * 64)
{
    r[0] = clamp | clamp << 3 | clamp << 6 | mag << 9 | min << 12 | mip << 17 | border << 22 | cmp << 26;
    r[1] = 0 | max_lod << 10;
    r[2] = 0;
}

// ---------------------------------------------------------------- execution environment
struct Ex {
    uint32_t type, base, lane, v[4], mask;
};

struct Env {
    std::vector<uint8_t> mem = std::vector<uint8_t>(1 << 20, 0);
    Stage s;
    Lanes l;
    std::vector<std::string> errs;
    std::vector<Ex> ex;
    std::vector<uint32_t> cfile = std::vector<uint32_t>(256 * 4, 0);
    std::vector<uint32_t> res = std::vector<uint32_t>(16 * 7, 0);
    std::vector<uint32_t> fres = std::vector<uint32_t>(16 * 7, 0);
    std::vector<uint32_t> smp = std::vector<uint32_t>(4 * 3, 0);
    std::vector<uint32_t> brd = std::vector<uint32_t>(4 * 4, 0);

    Env(Family f, bool pixel, uint32_t lanes)
    {
        s.family = f;
        s.pixel = pixel;
        s.start = 0x1000;
        s.fetch_start = 0x8000;
        s.gprs = 16;
        s.stack = 2;
        s.cfile = cfile.data();
        s.res = res.data();
        s.nres = 16;
        s.samp = smp.data();
        s.nsamp = 4;
        s.border = brd.data();
        s.mem.at = [this](uint64_t a, uint64_t n) -> uint8_t* { return a + n <= mem.size() ? &mem[a] : nullptr; };
        s.error = [this](const std::string& m) { errs.push_back(m); };
        s.exp = [this](uint32_t type, uint32_t base, uint32_t lane, const uint32_t v[4], uint32_t mask) {
            ex.push_back({type, base, lane, {v[0], v[1], v[2], v[3]}, mask});
        };
        l.resize(lanes);
    }
    void put32(uint64_t a, uint32_t v) { abi::wr_le32(&mem[a], v); }
    void load(uint64_t a, const std::vector<uint32_t>& d)
    {
        for (size_t i = 0; i < d.size(); ++i)
            put32(a + i * 4, d[i]);
    }
    void run(const Prog& p)
    {
        load(s.start, p.image());
        emu::r600::run(s, l);
    }
    uint32_t& g(uint32_t lane, uint32_t r, uint32_t c) { return l.reg(lane, r)[c]; }
    float gf(uint32_t lane, uint32_t r, uint32_t c) { return uf(l.reg(lane, r)[c]); }
    bool err_has(const std::string& sub) const
    {
        for (const auto& e : errs)
            if (e.find(sub) != std::string::npos)
                return true;
        return false;
    }
    void no_errors()
    {
        for (const auto& e : errs)
            printf("      error: %s\n", e.c_str());
        check(errs.empty(), "no model errors");
    }
};

const char* fam_name(Family f) { return f == Family::kR700 ? "R700" : "R600"; }

// VS epilogue: POS from gpr, PARAM 0 from gpr
void vs_end(Prog& p, uint32_t gpr)
{
    p.exp(EXPORT_DONE, POS, 60, gpr);
    p.exp(EXPORT_DONE, PARAM, 0, gpr, true);
}

// ---------------------------------------------------------------- tests
void test_alu_groups(Family f)
{
    ctx = std::string(fam_name(f)) + " ALU groups";
    Env e(f, false, 2);
    for (uint32_t i = 0; i < 2; ++i)
        for (uint32_t c = 0; c < 4; ++c) {
            e.g(i, 1, c) = fu(float(c + 1 + i));
            e.g(i, 2, c) = fu(float(10 * (c + 1)));
        }
    e.cfile[5 * 4 + 2] = fu(5.5f);
    std::vector<uint32_t> b;
    grp(f, b, {{.op = ADD, .s0 = R(1, 0), .s1 = R(2, 0), .dst = 3, .elem = 0},
              {.op = MUL, .s0 = R(1, 1), .s1 = L(0), .dst = 3, .elem = 1},
              {.op = MOV, .s0 = C(5, 2), .dst = 3, .elem = 2},
              {.op = MAX, .s0 = R(1, 3), .s1 = R(2, 1), .dst = 3, .elem = 3},
              {.op = RECIP_IEEE, .s0 = R(2, 2), .dst = 4, .elem = 0}},
        {fu(0.5f)});
    grp(f, b, {{.op = ADD, .s0 = PV(0), .s1 = PS(), .dst = 5, .elem = 0},
              {.op = MOV, .s0 = PV(3), .dst = 5, .elem = 1},
              {.op = MOV, .s0 = L(2), .dst = 5, .elem = 2},
              {.op = MOV, .s0 = L(3), .dst = 5, .elem = 3}},
        {0, 0, fu(7.0f), fu(9.0f)});
    // A lone vector-capable op that is LAST goes to the trans unit with ALU_INST_PREFER_VECTOR clear
    grp(f, b, {{.op = FRACT, .s0 = R(5, 2), .s1 = {}, .dst = 6, .elem = 0}});
    grp(f, b, {{.op = ADD, .s0 = PS(), .s1 = K(249), .dst = 6, .elem = 1}});
    Prog p(f);
    p.alu_cf(ALU, b);
    vs_end(p, 3);
    e.run(p);
    e.no_errors();
    for (uint32_t i = 0; i < 2; ++i) {
        near(e.gf(i, 3, 0), float(1 + i) + 10, "ADD x");
        near(e.gf(i, 3, 1), float(2 + i) * 0.5f, "MUL literal y");
        near(e.gf(i, 3, 2), 5.5f, "cfile z");
        near(e.gf(i, 3, 3), 20.0f + 0 * i, "MAX w");
        near(e.gf(i, 4, 0), 1.0f / 30.0f, "RECIP trans");
        near(e.gf(i, 5, 0), float(11 + i) + 1.0f / 30.0f, "PV.x + PS");
        near(e.gf(i, 5, 1), 20.0f, "PV.w");
        near(e.gf(i, 5, 2), 7.0f, "literal z (two literal slots)");
        near(e.gf(i, 5, 3), 9.0f, "literal w");
        near(e.gf(i, 6, 0), 0.0f, "FRACT");
        near(e.gf(i, 6, 1), 1.0f, "PS of trans FRACT + 1");
    }
    check(e.ex.size() == 4, "two exports per lane");
    if (e.ex.size() == 4) {
        check(e.ex[0].type == POS && e.ex[0].base == 60 && e.ex[0].mask == 15, "POS export fields");
        check(e.ex[3].type == PARAM && e.ex[3].lane == 1 && e.ex[3].v[0] == e.g(1, 3, 0), "PARAM export value");
    }
}

void test_read_ports(Family f)
{
    ctx = std::string(fam_name(f)) + " read ports";
    auto run = [&](const std::vector<A>& g, std::vector<uint32_t> lit = {}) {
        Env e(f, false, 1);
        std::vector<uint32_t> b;
        grp(f, b, g, lit);
        Prog p(f);
        p.alu_cf(ALU, b);
        vs_end(p, 0);
        e.run(p);
        return e.errs;
    };
    auto has = [](const std::vector<std::string>& v, const char* s) {
        for (auto& x : v)
            if (x.find(s) != std::string::npos)
                return true;
        return false;
    };
    // x: R1.x cycle 0, R2.x cycle 1; y: src1 R3.x in cycle 1 of element x collides with R2
    auto e1 = run({{.op = ADD, .s0 = R(1, 0), .s1 = R(2, 0), .dst = 4, .elem = 0},
        {.op = ADD, .s0 = R(1, 0), .s1 = R(3, 0), .dst = 4, .elem = 1}});
    check(has(e1, "read port violation") && has(e1, "R3.x"), "element x cycle 1 conflict reported");
    // Same group with VEC_021 on y moves R3.x to cycle 2; src0 R1.x shares the reservation
    auto e2 = run({{.op = ADD, .s0 = R(1, 0), .s1 = R(2, 0), .dst = 4, .elem = 0},
        {.op = ADD, .s0 = R(1, 0), .s1 = R(3, 0), .dst = 4, .elem = 1, .bs = 1},
        {.op = RECIP_IEEE, .s0 = R(2, 0), .dst = 5, .elem = 0, .bs = 1}});
    check(e2.empty(), "legal VEC_021 + SCL_122 group passes");
    for (auto& x : e2)
        printf("      error: %s\n", x.c_str());
    // Trans: one constant occupies cycle 0, a GPR in cycle 0 (SCL_210 src2) is illegal
    auto e3 = run({{.op = MOV, .s0 = R(1, 0), .dst = 4, .elem = 0},
        {.op = MULADD, .op3 = true, .s0 = L(0), .s1 = R(1, 1), .s2 = R(2, 2), .dst = 5, .elem = 0}},
        {fu(2.0f)});
    check(has(e3, "collides with 1 constant"), "trans constant/GPR cycle conflict reported");
    auto e4 = run({{.op = MOV, .s0 = R(1, 0), .dst = 4, .elem = 0},
        {.op = MULADD, .op3 = true, .s0 = L(0), .s1 = R(1, 1), .s2 = R(2, 2), .dst = 5, .elem = 0, .bs = 1}},
        {fu(2.0f)});
    check(e4.empty(), "trans SCL_122 with one constant passes");
    // Constant file ports: R600 four elements, R700 two xy/zw pairs
    auto e5 = run({{.op = MOV, .s0 = C(0, 0), .dst = 4, .elem = 0}, {.op = MOV, .s0 = C(0, 1), .dst = 4, .elem = 1},
        {.op = MOV, .s0 = C(1, 2), .dst = 4, .elem = 2}, {.op = MOV, .s0 = C(1, 3), .dst = 4, .elem = 3}});
    check(e5.empty(), "four constant elements in two pairs pass");
    auto e6 = run({{.op = MOV, .s0 = C(0, 0), .dst = 4, .elem = 0}, {.op = MOV, .s0 = C(1, 1), .dst = 4, .elem = 1},
        {.op = MOV, .s0 = C(2, 2), .dst = 4, .elem = 2}});
    check(has(e6, "constant read ports") == (f == Family::kR700), "three constant pairs only fail on R700");
    auto e7 = run({{.op = MOV, .s0 = C(0, 0), .dst = 4, .elem = 0}, {.op = MOV, .s0 = C(1, 1), .dst = 4, .elem = 1},
        {.op = MOV, .s0 = C(2, 2), .dst = 4, .elem = 2}, {.op = MOV, .s0 = C(3, 3), .dst = 4, .elem = 3},
        {.op = MOV, .s0 = C(4, 0), .dst = 5, .elem = 0}});
    check(has(e7, "constant read ports"), "five constant elements fail");
    // Slot rules
    auto e8 = run({{.op = COS, .s0 = R(1, 0), .dst = 4, .elem = 0}, {.op = SIN, .s0 = R(1, 1), .dst = 4, .elem = 1}});
    check(has(e8, "already used") && has(e8, "not the last"), "two trans-only ops in one group reported");
    auto e9 = run({{.op = MOV, .s0 = PV(1), .dst = 4, .elem = 0}});
    check(has(e9, "PV.y not written"), "PV read in the first group reported");
    auto e10 = run({{.op = ADD, .s0 = R(1, 0), .s1 = R(1, 0), .dst = 4, .elem = 0},
        {.op = MOV, .s0 = R(2, 0), .dst = 4, .elem = 0}, {.op = MOV, .s0 = R(3, 1), .dst = 4, .elem = 0}});
    check(has(e10, "slot t already used"), "third op for element x reported");
}

void test_int_ops(Family f)
{
    ctx = std::string(fam_name(f)) + " integer ops";
    Env e(f, false, 1);
    e.g(0, 1, 0) = fu(-7.75f);
    e.g(0, 1, 1) = 0xf0f0f0f0;
    e.g(0, 1, 2) = 100;
    e.g(0, 1, 3) = 0;
    std::vector<uint32_t> b;
    grp(f, b, {{.op = AND_INT, .s0 = R(1, 1), .s1 = L(0), .dst = 2, .elem = 0},
              {.op = SUB_INT, .s0 = R(1, 2), .s1 = L(1), .dst = 2, .elem = 1},
              {.op = CNDE_INT, .op3 = true, .s0 = R(1, 3), .s1 = L(0), .s2 = L(1), .dst = 2, .elem = 2},
              {.op = SETGT_INT, .s0 = R(1, 2), .s1 = L(1), .dst = 2, .elem = 3},
              {.op = FLT_TO_INT, .s0 = R(1, 0), .dst = 3, .elem = 0}},
        {0x0000ffff, 3});
    grp(f, b, {{.op = LSHR_INT, .s0 = R(1, 1), .s1 = K(250), .dst = 3, .elem = 1}});
    grp(f, b, {{.op = MULLO_INT, .s0 = R(1, 2), .s1 = K(251), .dst = 3, .elem = 2}});
    grp(f, b, {{.op = INT_TO_FLT, .s0 = R(3, 2), .dst = 3, .elem = 3}});
    Prog p(f);
    p.alu_cf(ALU, b);
    vs_end(p, 0);
    e.run(p);
    e.no_errors();
    check(e.g(0, 2, 0) == 0xf0f0, "AND_INT");
    check(e.g(0, 2, 1) == 97, "SUB_INT");
    check(e.g(0, 2, 2) == 0xffff, "CNDE_INT");
    check(e.g(0, 2, 3) == 0xffffffff, "SETGT_INT");
    check(e.g(0, 3, 0) == uint32_t(-7), "FLT_TO_INT truncates");
    check(e.g(0, 3, 1) == 0x78787878, "LSHR_INT");
    check(e.g(0, 3, 2) == uint32_t(-100), "MULLO_INT");
    near(e.gf(0, 3, 3), -100.0f, "INT_TO_FLT");
}

void test_reduce_mova(Family f)
{
    ctx = std::string(fam_name(f)) + " DOT4/CUBE/MOVA";
    Env e(f, false, 1);
    for (uint32_t c = 0; c < 4; ++c) {
        e.g(0, 1, c) = fu(float(c + 1));
        e.g(0, 2, c) = fu(float(2 * c + 1));
        e.g(0, 8 + c, 1) = fu(float(100 + c));
    }
    e.g(0, 3, 0) = fu(0.5f);
    e.g(0, 3, 1) = fu(-0.25f);
    e.g(0, 3, 2) = fu(-2.0f);
    e.g(0, 4, 0) = 2;
    std::vector<uint32_t> b;
    std::vector<A> dot;
    for (uint32_t c = 0; c < 4; ++c)
        dot.push_back({.op = DOT4, .s0 = R(1, c), .s1 = R(2, c), .dst = 5, .elem = c, .wm = c == 0});
    grp(f, b, dot);
    static const uint32_t zzxy[4] = {2, 2, 0, 1}, yxzz[4] = {1, 0, 2, 2};
    std::vector<A> cube;
    for (uint32_t c = 0; c < 4; ++c)
        cube.push_back({.op = CUBE, .s0 = R(3, zzxy[c]), .s1 = R(3, yxzz[c]), .dst = 6, .elem = c, .bs = 0});
    grp(f, b, cube);
    grp(f, b, {{.op = MOVA_INT, .s0 = R(4, 0), .dst = 0, .elem = 0, .wm = false}});
    grp(f, b, {{.op = MOV, .s0 = {8, 1, false, false, true}, .dst = 7, .elem = 0, .im = 0}});
    Prog p(f);
    p.alu_cf(ALU, b);
    vs_end(p, 0);
    e.run(p);
    e.no_errors();
    near(e.gf(0, 5, 0), 1 * 1 + 2 * 3 + 3 * 5 + 4 * 7, "DOT4");
    // -Z face: sc = -x, tc = -y, ma = z
    near(e.gf(0, 6, 0), 0.25f, "CUBE tc");
    near(e.gf(0, 6, 1), -0.5f, "CUBE sc");
    near(e.gf(0, 6, 2), -4.0f, "CUBE 2*ma");
    near(e.gf(0, 6, 3), 5.0f, "CUBE face");
    near(e.gf(0, 7, 0), 102.0f, "AR relative GPR read");

    Env e2(f, false, 1);
    std::vector<uint32_t> b2;
    grp(f, b2, {{.op = MOV, .s0 = {8, 1, false, false, true}, .dst = 7, .elem = 0}});
    grp(f, b2, {{.op = MOVA_INT, .s0 = R(4, 0), .dst = 0, .elem = 0, .wm = false},
               {.op = MOV, .s0 = {8, 1, false, false, true}, .dst = 7, .elem = 1}});
    Prog p2(f);
    p2.alu_cf(ALU, b2);
    vs_end(p2, 0);
    e2.run(p2);
    check(e2.err_has("before a MOVA"), "AR use before MOVA reported");
    check(e2.err_has("MOVA* in an instruction group that uses relative"), "MOVA with relative addressing reported");
}

// 8x8 RGBA8 texture, 1D tiled, levels 8x8 / 4x4 / 2x2; texel (x, y) of level L = (30x, 30y, 80L, 255)
constexpr uint64_t kTex = 0x10000;

void fill_tex(Env& e)
{
    for (uint32_t lv = 0; lv < 3; ++lv) {
        uint32_t n = 8 >> lv;
        Surf s{kTex + lv * 256, k1DTiledThin1, 0, 8, 8, 4, 1, {}};
        for (uint32_t y = 0; y < n; ++y)
            for (uint32_t x = 0; x < n; ++x)
                e.put32(surf_offset(s, x, y, 0), 30 * x | (30 * y) << 8 | (80 * lv) << 16 | 0xffu << 24);
    }
    TexDesc t;
    t.mode = k1DTiledThin1;
    t.base = kTex;
    t.mip = kTex + 256;
    t.last_level = 2;
    tex_res(&e.res[0], t);
}

void test_tex(Family f)
{
    ctx = std::string(fam_name(f)) + " TEX";
    // VS: implicit LOD is 0
    struct Case {
        float u, v, lod;
        uint32_t clamp, mag, mip, op;
        float r, g, b, a;
        const char* name;
    };
    const float k = 1.0f / 255.0f;
    const Case cs[] = {
        {2.5f / 8, 3.5f / 8, 0, 0, 0, 0, 16, 60 * k, 90 * k, 0, 1, "point texel (2,3) through 1D tiling"},
        {3.0f / 8, 3.5f / 8, 0, 0, 1, 0, 16, 75 * k, 90 * k, 0, 1, "bilinear between texels 2 and 3"},
        {-0.5f / 8, 0.5f / 8, 0, 0, 0, 0, 16, 210 * k, 0, 0, 1, "WRAP"},
        {-0.5f / 8, 0.5f / 8, 0, 1, 0, 0, 16, 0, 0, 0, 1, "MIRROR"},
        {-0.5f / 8, 0.5f / 8, 0, 2, 0, 0, 16, 0, 0, 0, 1, "CLAMP_LAST_TEXEL"},
        {-1.5f / 8, 0.5f / 8, 0, 3, 0, 0, 16, 30 * k, 0, 0, 1, "MIRROR_ONCE_LAST_TEXEL"},
        {-0.5f / 8, 0.5f / 8, 0, 6, 0, 0, 16, 1, 1, 1, 1, "CLAMP_BORDER opaque white"},
        {0.0f, 0.5f / 8, 0, 4, 1, 0, 16, 0.5f, 0.5f, 0.5f, 1, "CLAMP_HALF_BORDER blends with border"},
        {9.5f / 8, 0.5f / 8, 0, 1, 0, 0, 16, 180 * k, 0, 0, 1, "MIRROR second period"},
        {2.5f / 8, 2.5f / 8, 1, 0, 0, 1, 17, 30 * k, 30 * k, 80 * k, 1, "SAMPLE_L level 1"},
        {2.5f / 8, 3.5f / 8, 0.5f, 0, 0, 2, 17, 45 * k, 60 * k, 40 * k, 1, "SAMPLE_L linear mip 0.5"},
        {0.5f / 8, 0.5f / 8, 7, 0, 0, 1, 17, 0, 0, 160 * k, 1, "SAMPLE_L clamped to LAST_LEVEL"},
    };
    for (const Case& c : cs) {
        Env e(f, false, 1);
        fill_tex(e);
        sampler(&e.smp[0], c.clamp, c.mag, c.mag, c.mip, 2);
        e.g(0, 0, 0) = fu(c.u);
        e.g(0, 0, 1) = fu(c.v);
        e.g(0, 0, 3) = fu(c.lod);
        std::vector<uint32_t> t;
        tex(t, {.op = c.op, .res = 0, .samp = 0, .src = 0, .dst = 1});
        Prog p(f);
        p.fetch_cf(CF_TEX, t);
        vs_end(p, 1);
        e.run(p);
        ctx = std::string(fam_name(f)) + " TEX " + c.name;
        e.no_errors();
        near(e.gf(0, 1, 0), c.r, "r", 2e-3f);
        near(e.gf(0, 1, 1), c.g, "g", 2e-3f);
        near(e.gf(0, 1, 2), c.b, "b", 2e-3f);
        near(e.gf(0, 1, 3), c.a, "a", 2e-3f);
    }

    // PS: a quad with two texels between pixels selects level 1
    ctx = std::string(fam_name(f)) + " TEX PS derivatives";
    Env e(f, true, 4);
    fill_tex(e);
    sampler(&e.smp[0], 0, 0, 0, 1);
    for (uint32_t i = 0; i < 4; ++i) {
        e.g(i, 0, 0) = fu(2.5f / 8 + (i & 1) * 2.0f / 8);
        e.g(i, 0, 1) = fu(2.5f / 8 + (i >> 1) * 2.0f / 8);
    }
    e.l.active[3] = 0;
    std::vector<uint32_t> t;
    tex(t, {.op = 16, .dst = 1});
    tex(t, {.op = 7, .dst = 2});    // GET_GRADIENTS_H
    tex(t, {.op = 8, .dst = 3});    // GET_GRADIENTS_V
    Prog p(f);
    p.fetch_cf(CF_TEX, t);
    p.exp(EXPORT_DONE, PIXEL, 0, 1, true);
    e.run(p);
    e.no_errors();
    near(e.gf(0, 1, 0), 30.0f / 255, "level 1 selected");
    near(e.gf(0, 1, 2), 80.0f / 255, "level 1 blue");
    near(e.gf(3, 1, 0), 60.0f / 255, "helper pixel samples level 1 too");
    near(e.gf(2, 2, 0), 0.25f, "GET_GRADIENTS_H");
    near(e.gf(1, 3, 1), 0.25f, "GET_GRADIENTS_V");
    check(e.ex.size() == 3, "helper pixel does not export");
}

void test_tex_formats(Family f)
{
    ctx = std::string(fam_name(f)) + " TEX LD / SAMPLE_C / BC1";
    Env e(f, false, 2);
    // FMT_8 NUM_FORMAT_INT, linear general: raw integers
    for (uint32_t x = 0; x < 8; ++x)
        e.mem[0x11000 + x] = uint8_t(3 * x + 200);
    TexDesc t;
    t.fmt = 1;
    t.h = 1;
    t.num = 1;
    t.base = 0x11000;
    t.sel = swz(0, 4, 4, 5);
    tex_res(&e.res[7], t);
    // FMT_32_FLOAT depth 8x1, values x / 8
    for (uint32_t x = 0; x < 8; ++x)
        e.put32(0x12000 + 4 * x, fu(float(x) / 8));
    TexDesc d;
    d.fmt = 14;
    d.h = 1;
    d.base = 0x12000;
    d.sel = swz(0, 0, 0, 0);
    tex_res(&e.res[14], d);
    sampler(&e.smp[3 * 3], 2, 0, 0, 0, 0, 1);
    // BC1 4x4 block: c0 = red, c1 = blue, texel (1,0) index 1, texel (2,0) index 2
    e.put32(0x13000, 0xf800 | 0x001f << 16);
    e.put32(0x13004, 1u << 2 | 2u << 4);
    TexDesc bc;
    bc.fmt = 49;
    bc.w = bc.h = 4;
    bc.pitch = 8;
    bc.base = 0x13000;
    tex_res(&e.res[21], bc);
    sampler(&e.smp[0], 2, 0, 0, 0);
    for (uint32_t i = 0; i < 2; ++i) {
        e.g(i, 0, 0) = 5 + i;
        e.g(i, 0, 1) = 0;
        e.g(i, 0, 2) = 0;
        e.g(i, 0, 3) = 0;
        e.g(i, 1, 0) = fu(2.5f / 8 + i / 8.0f);
        e.g(i, 1, 3) = fu(0.3f);
        e.g(i, 4, 0) = fu((1.5f + i) / 4);
        e.g(i, 4, 1) = fu(0.5f / 4);
    }
    std::vector<uint32_t> tx;
    tex(tx, {.op = 3, .res = 1, .src = 0, .dst = 2, .norm = false});
    tex(tx, {.op = 24, .res = 2, .samp = 3, .src = 1, .dst = 3});
    tex(tx, {.op = 16, .res = 3, .samp = 0, .src = 4, .dst = 5});
    Prog p(f);
    p.fetch_cf(CF_TEX, tx);
    vs_end(p, 0);
    e.run(p);
    e.no_errors();
    check(e.g(0, 2, 0) == 215 && e.g(1, 2, 0) == 218, "LD FMT_8 INT raw value");
    check(e.g(0, 2, 1) == 0 && e.g(0, 2, 3) == 1, "LD DST_SEL 0 and integer 1");
    near(e.gf(0, 3, 0), 0.0f, "SAMPLE_C 0.3 < 0.25 fails");
    near(e.gf(1, 3, 0), 1.0f, "SAMPLE_C 0.3 < 0.375 passes");
    near(e.gf(0, 5, 0), 0.0f, "BC1 texel 1 red");
    near(e.gf(0, 5, 2), 1.0f, "BC1 texel 1 blue");
    near(e.gf(1, 5, 0), 2.0f / 3, "BC1 texel 2 interpolated red");
}

constexpr uint64_t kVb = 0x20000;

void fill_vb(Env& e, uint32_t* res)
{
    for (uint32_t i = 0; i < 4; ++i)
        for (uint32_t c = 0; c < 4; ++c)
            e.put32(kVb + i * 16 + c * 4, fu(c == 3 ? 1.0f : float(i * (c + 1))));
    vtx_res(res, kVb, 64, 16);
}

void test_vtx(Family f)
{
    ctx = std::string(fam_name(f)) + " VTX";
    Env e(f, false, 5);
    fill_vb(e, &e.res[2 * 7]);
    e.s.base_vtx = 1;
    for (uint32_t i = 0; i < 5; ++i)
        e.g(i, 0, 0) = i;
    std::vector<uint32_t> v;
    vtx(v, {.buf = 2, .dst = 1, .fmt = 35});
    vtx(v, {.buf = 2, .dst = 2, .fmt = 29 + 1, .offset = 8, .dsel = {1, 0, 4, 5}});
    vtx(v, {.buf = 2, .dst = 3, .fmt = 35, .ft = 2});
    Prog p(f);
    p.fetch_cf(CF_VTX, v);
    vs_end(p, 1);
    e.run(p);
    e.no_errors();
    for (uint32_t i = 0; i < 4; ++i) {
        uint32_t vi = i + 1;
        float want = vi < 4 ? float(vi) : 0.0f;
        near(e.gf(i, 1, 0), want, "32_32_32_32_FLOAT x with BASE_VTX");
        near(e.gf(i, 1, 3), vi < 4 ? 1.0f : 0.0f, "w");
        near(e.gf(i, 2, 0), vi < 4 ? 1.0f : 0.0f, "32_32_FLOAT at offset 8, swizzled");
        near(e.gf(i, 2, 1), vi < 4 ? float(3 * vi) : 0.0f, "z component");
        near(e.gf(i, 2, 3), 1.0f, "DST_SEL 1");
        near(e.gf(i, 3, 1), float(2 * i), "NO_INDEX_OFFSET");
    }
    check(e.g(4, 1, 0) == 0 && e.g(4, 1, 3) == 0, "out-of-range fetch returns zero");

    // Fetch shader: CALL_FS jumps to SQ_PGM_START_FS, VTX there reads the fetch resources
    ctx = std::string(fam_name(f)) + " CALL_FS";
    Env e2(f, false, 2);
    fill_vb(e2, &e2.fres[0]);
    e2.s.fetch_res = e2.fres.data();
    e2.s.nfetch_res = 16;
    e2.s.stack = 1;
    for (uint32_t i = 0; i < 2; ++i)
        e2.g(i, 0, 0) = i + 2;
    Prog fs(f);
    std::vector<uint32_t> fv;
    vtx(fv, {.buf = 0, .dst = 1, .fmt = 35});
    fs.fetch_cf(CF_VTX, fv);
    fs.cfw(CF_RETURN);
    e2.load(e2.s.fetch_start, fs.image());
    Prog p2(f);
    p2.cfw(CF_CALL_FS);
    p2.exp(EXPORT_DONE, POS, 60, 1);
    p2.exp(EXPORT_DONE, PARAM, 0, 1, true, swz(2, 1, 0, 7));
    e2.run(p2);
    e2.no_errors();
    check(e2.ex.size() == 4, "two exports per vertex");
    if (e2.ex.size() == 4) {
        near(uf(e2.ex[0].v[0]), 2.0f, "POS x of vertex 2");
        near(uf(e2.ex[1].v[0]), 3.0f, "POS x of vertex 3");
        near(uf(e2.ex[3].v[0]), 9.0f, "PARAM swizzled z of vertex 3");
        check(e2.ex[3].mask == 7, "SEL_MASK clears the W mask bit");
        check(e2.ex[2].type == PARAM && e2.ex[2].base == 0 && e2.ex[2].lane == 0, "PARAM export order");
    }
}

void test_kill(Family f)
{
    ctx = std::string(fam_name(f)) + " KILL";
    Env e(f, true, 4);
    for (uint32_t i = 0; i < 4; ++i)
        e.g(i, 0, 0) = fu(float(i & 1));
    std::vector<uint32_t> b;
    grp(f, b, {{.op = KILLGT, .s0 = R(0, 0), .s1 = K(248), .dst = 1, .elem = 0}});
    Prog p(f);
    p.alu_cf(ALU, b);
    p.exp(EXPORT_DONE, PIXEL, 0, 0, true);
    e.run(p);
    e.no_errors();
    check(e.ex.size() == 2 && e.ex[0].lane == 0 && e.ex[1].lane == 2, "killed pixels export nothing");
    near(e.gf(1, 1, 0), 1.0f, "KILLGT result 1.0 for a killed pixel");
}

// if (R0.x > 1) R2.x = 100 else R2.x = 200, encoded like an ALU_PUSH_BEFORE / JUMP / ELSE / POP_AFTER chain
void test_branch(Family f)
{
    for (int variant = 0; variant < 2; ++variant) {
        ctx = std::string(fam_name(f)) + (variant ? " branch (all lanes taken)" : " branch");
        Env e(f, false, 4);
        e.s.stack = 1;
        for (uint32_t i = 0; i < 4; ++i)
            e.g(i, 0, 0) = variant ? 5 : i;
        std::vector<uint32_t> c0, c1, c2;
        grp(f, c0, {{.op = PRED_SETGT_INT, .s0 = R(0, 0), .s1 = K(250), .dst = 1, .elem = 0, .wm = false,
                    .uem = true, .up = true}});
        grp(f, c1, {{.op = MOV, .s0 = L(0), .dst = 2, .elem = 0}}, {100});
        grp(f, c2, {{.op = MOV, .s0 = L(0), .dst = 2, .elem = 0}}, {200});
        Prog p(f);
        p.alu_cf(ALU_PUSH_BEFORE, c0);
        uint32_t j = p.cfw(CF_JUMP);
        p.alu_cf(ALU, c1);
        uint32_t el = p.cfw(CF_ELSE, 0, 1, 1);
        p.patch(j, el);
        p.alu_cf(ALU_POP_AFTER, c2);
        p.patch(el, p.idx());
        vs_end(p, 2);
        e.run(p);
        e.no_errors();
        for (uint32_t i = 0; i < 4; ++i)
            check(e.g(i, 2, 0) == ((variant || i > 1) ? 100u : 200u), "lane " + std::to_string(i));
        check(e.ex.size() == 8, "all lanes export after the POP");
    }
}

// for (R1.x = 0;;) { R1.x++; if (R1.x >= R0.x) break; }
void test_loop(Family f)
{
    for (uint32_t stack = 1; stack <= 2; ++stack) {
        ctx = std::string(fam_name(f)) + " DX10 loop STACK_SIZE " + std::to_string(stack);
        Env e(f, false, 4);
        e.s.stack = stack;
        const uint32_t n[4] = {1, 2, 3, 5};
        for (uint32_t i = 0; i < 4; ++i)
            e.g(i, 0, 0) = n[i];
        std::vector<uint32_t> inc, cmp;
        grp(f, inc, {{.op = ADD_INT, .s0 = R(1, 0), .s1 = K(250), .dst = 1, .elem = 0}});
        grp(f, cmp, {{.op = PRED_SETGE_INT, .s0 = R(1, 0), .s1 = R(0, 0), .dst = 2, .elem = 0, .wm = false,
                     .uem = true, .up = true}});
        Prog p(f);
        uint32_t ls = p.cfw(CF_LOOP_START_DX10);
        p.alu_cf(ALU, inc);
        p.alu_cf(ALU_PUSH_BEFORE, cmp);
        uint32_t j = p.cfw(CF_JUMP, 0, 1, 1);
        uint32_t br = p.cfw(CF_LOOP_BREAK);
        p.cfw(CF_POP, 0, 1, 1);
        uint32_t le = p.cfw(CF_LOOP_END, ls + 1);
        p.patch(j, le);
        p.patch(br, le);
        p.patch(ls, le + 1);
        vs_end(p, 1);
        e.run(p);
        for (uint32_t i = 0; i < 4; ++i)
            check(e.g(i, 1, 0) == n[i], "lane " + std::to_string(i) + " iterations");
        // Loop entry + one push + two reserved subentries need 7 of 4-subentry entries
        if (stack == 1)
            check(e.err_has("stack overflow"), "STACK_SIZE 1 overflow reported");
        else
            e.no_errors();
    }
}

void test_errors(Family f)
{
    ctx = std::string(fam_name(f)) + " structural errors";
    {
        Env e(f, false, 1);
        Prog p(f);
        p.cfw(CF_RETURN);
        vs_end(p, 0);
        e.run(p);
        check(e.err_has("RETURN outside of a subroutine"), "RETURN outside a subroutine");
    }
    {
        Env e(f, false, 1);
        std::vector<uint32_t> b;
        grp(f, b, {{.op = MOV, .s0 = R(1, 0), .dst = 2, .elem = 0}});
        Prog p(f);
        p.alu_cf(ALU, b);
        p.exp(EXPORT_DONE, PARAM, 0, 0, true);
        e.run(p);
        check(e.err_has("without EXPORT_DONE of type POS"), "missing POS export");
    }
    {
        Env e(f, false, 1);
        std::vector<uint32_t> t;
        tex(t, {.op = 16});
        Prog p(f);
        uint32_t a = p.clause(t);
        p.cfw(CF_TEX, a + 1);
        vs_end(p, 0);
        e.run(p);
        check(e.err_has("not 16-byte aligned"), "misaligned TEX clause");
    }
    {
        Env e(f, false, 1);
        Prog p(f);
        p.exp(EXPORT_DONE, POS, 12, 0);
        p.exp(EXPORT_DONE, PARAM, 0, 20, true);
        e.run(p);
        check(e.err_has("ARRAY_BASE 12 out of range"), "POS ARRAY_BASE range");
        check(e.err_has("beyond NUM_GPRS"), "export GPR beyond NUM_GPRS");
    }
}

// DX9 loop: count 3, init 2, step 1; R1.x += R[4 + aL].x
void test_dx9_loop(Family f)
{
    ctx = std::string(fam_name(f)) + " DX9 loop";
    Env e(f, false, 2);
    e.s.stack = 1;
    uint32_t lc[32] = {3 | 2 << 12 | 1 << 24};
    e.s.loop_const = lc;
    const float v[3] = {1, 10, 100};
    for (uint32_t i = 0; i < 2; ++i)
        for (uint32_t k = 0; k < 3; ++k)
            e.g(i, 6 + k, 0) = fu(v[k] * float(i + 1));
    std::vector<uint32_t> b;
    grp(f, b, {{.op = ADD, .s0 = R(1, 0), .s1 = {4, 0, false, false, true}, .dst = 1, .elem = 0, .im = 4}});
    Prog p(f);
    uint32_t ls = p.cfw(CF_LOOP_START);
    p.alu_cf(ALU, b);
    uint32_t le = p.cfw(CF_LOOP_END, ls + 1);
    p.patch(ls, le + 1);
    vs_end(p, 1);
    e.run(p);
    e.no_errors();
    near(e.gf(0, 1, 0), 111.0f, "aL relative sum lane 0");
    near(e.gf(1, 1, 0), 222.0f, "aL relative sum lane 1");
}

// DX10 loop with ALU_BREAK: lanes failing R0.x > R1.x leave the loop
void test_alu_break(Family f)
{
    ctx = std::string(fam_name(f)) + " ALU_BREAK";
    Env e(f, false, 4);
    e.s.stack = 1;
    const uint32_t n[4] = {1, 4, 2, 3};
    for (uint32_t i = 0; i < 4; ++i)
        e.g(i, 0, 0) = n[i];
    std::vector<uint32_t> inc, cmp;
    grp(f, inc, {{.op = ADD_INT, .s0 = R(1, 0), .s1 = K(250), .dst = 1, .elem = 0}});
    grp(f, cmp, {{.op = PRED_SETGT_INT, .s0 = R(0, 0), .s1 = R(1, 0), .dst = 2, .elem = 0, .wm = false,
                 .uem = true, .up = true}});
    Prog p(f);
    uint32_t ls = p.cfw(CF_LOOP_START_DX10);
    p.alu_cf(ALU, inc);
    p.alu_cf(ALU_BREAK, cmp);
    uint32_t le = p.cfw(CF_LOOP_END, ls + 1);
    p.patch(ls, le + 1);
    vs_end(p, 1);
    e.run(p);
    e.no_errors();
    for (uint32_t i = 0; i < 4; ++i)
        check(e.g(i, 1, 0) == n[i], "lane " + std::to_string(i));
}

void test_kcache(Family f)
{
    ctx = std::string(fam_name(f)) + " kcache";
    Env e(f, false, 1);
    e.s.dx9_consts = false;
    uint64_t cb[16] = {};
    uint32_t cs[16] = {};
    cb[2] = 0x30000;
    cs[2] = 2;
    e.s.cbuf = cb;
    e.s.cbuf_size = cs;
    e.put32(0x30000 + 19 * 16 + 4, fu(42.0f));
    std::vector<uint32_t> b;
    grp(f, b, {{.op = MOV, .s0 = K(128 + 3), .dst = 1, .elem = 0}});
    b[0] |= 1u << 10;   // SRC0_CHAN y
    Prog p(f);
    p.alu_cf(ALU, b, 1, 2, 1);
    vs_end(p, 0);
    e.run(p);
    e.no_errors();
    near(e.gf(0, 1, 0), 42.0f, "LOCK_1 line 1 of buffer 2, constant 19.y");

    Env e2(f, false, 1);
    e2.s.dx9_consts = false;
    e2.s.cbuf = cb;
    e2.s.cbuf_size = cs;
    std::vector<uint32_t> b2;
    grp(f, b2, {{.op = MOV, .s0 = K(128 + 16), .dst = 1, .elem = 0}});
    Prog p2(f);
    p2.alu_cf(ALU, b2, 1, 2, 1);
    vs_end(p2, 0);
    e2.run(p2);
    check(e2.err_has("unlocked line"), "second line without LOCK_2 reported");

    Env e3(f, false, 1);
    std::vector<uint32_t> b3;
    grp(f, b3, {{.op = MOV, .s0 = K(128), .dst = 1, .elem = 0}});
    Prog p3(f);
    p3.alu_cf(ALU, b3, 1, 2, 1);
    vs_end(p3, 0);
    e3.run(p3);
    check(e3.err_has("DX9_CONSTS set"), "kcache in DX9 constant mode reported");
}

void test_predication(Family f)
{
    ctx = std::string(fam_name(f)) + " predication";
    Env e(f, false, 2);
    for (uint32_t i = 0; i < 2; ++i)
        e.g(i, 1, 0) = fu(float(i));
    std::vector<uint32_t> b;
    grp(f, b, {{.op = PRED_SETGT, .s0 = R(1, 0), .s1 = K(252), .dst = 3, .elem = 0, .wm = false, .up = true}});
    grp(f, b, {{.op = MOV, .s0 = K(249), .dst = 2, .elem = 0, .ps = 3},
              {.op = MOV, .s0 = K(249), .dst = 2, .elem = 1, .ps = 2}});
    Prog p(f);
    p.alu_cf(ALU, b);
    vs_end(p, 2);
    e.run(p);
    e.no_errors();
    near(e.gf(0, 2, 0), 0.0f, "PRED_SEL_ONE skipped on lane 0");
    near(e.gf(0, 2, 1), 1.0f, "PRED_SEL_ZERO executed on lane 0");
    near(e.gf(1, 2, 0), 1.0f, "PRED_SEL_ONE executed on lane 1");
    near(e.gf(1, 2, 1), 0.0f, "PRED_SEL_ZERO skipped on lane 1");
    check(e.ex.size() == 4, "UPDATE_PRED alone keeps both lanes active");
}

void test_call_temps(Family f)
{
    ctx = std::string(fam_name(f)) + " CALL/RETURN, clause temporaries";
    Env e(f, false, 1);
    e.s.stack = 1;
    e.s.clause_temps = 4;
    std::vector<uint32_t> sub, c2;
    grp(f, sub, {{.op = MOV, .s0 = L(0), .dst = 127, .elem = 0}}, {fu(4.0f)});
    grp(f, sub, {{.op = MOV, .s0 = R(127, 0), .dst = 1, .elem = 0}});
    grp(f, c2, {{.op = MOV, .s0 = R(127, 0), .dst = 1, .elem = 1}});
    Prog p(f);
    uint32_t call = p.cfw(CF_CALL, 0, 1, 0, false, 0, 0, false, 1);
    p.alu_cf(ALU, c2);
    vs_end(p, 1);
    p.patch(call, p.idx());
    p.alu_cf(ALU, sub);
    p.cfw(CF_RETURN);
    e.run(p);
    near(e.gf(0, 1, 0), 4.0f, "subroutine result through a clause temporary");
    check(e.errs.size() == 1 && e.err_has("clause temporary R127.x not written in this clause"),
        "clause temporary does not survive the clause");
    check(e.ex.size() == 2, "exports after RETURN");
}

void test_formats(Family f)
{
    ctx = std::string(fam_name(f)) + " formats";
    Env e(f, false, 1);
    uint64_t b = 0x21000;
    e.put32(b, 0x80007f81u);    // bytes 81 7f 00 80
    e.put32(b + 4, 1023u | 512u << 20 | 3u << 30);
    e.put32(b + 8, 0x3e00u | 0xc000u << 16);
    e.mem[b + 12] = 0x3f;   // big-endian 1.0f
    e.mem[b + 13] = 0x80;
    e.mem[b + 14] = 0;
    e.mem[b + 15] = 0;
    vtx_res(&e.res[0], b, 16, 0);
    std::vector<uint32_t> v;
    vtx(v, {.dst = 1, .fmt = 26, .sgn = true});
    vtx(v, {.dst = 2, .fmt = 26, .num = 1, .sgn = true});
    vtx(v, {.dst = 3, .fmt = 25, .offset = 4});
    vtx(v, {.dst = 4, .fmt = 16, .offset = 8});
    vtx(v, {.dst = 5, .fmt = 14, .offset = 12, .endian = 2});
    vtx(v, {.dst = 6, .fmt = 26, .num = 2});
    // FMT_5_6_5 texture texel: X = bits 4:0, Y = 10:5, Z = 15:11
    e.put32(0x22000, 0xf81f | 0x07e0u << 16);
    TexDesc t;
    t.fmt = 8;
    t.h = 1;
    t.base = 0x22000;
    tex_res(&e.res[7], t);
    e.g(0, 0, 0) = 0;
    e.g(0, 7, 0) = 1;
    e.g(0, 7, 1) = e.g(0, 7, 2) = e.g(0, 7, 3) = 0;
    std::vector<uint32_t> tx;
    tex(tx, {.op = 3, .res = 1, .src = 7, .dst = 8, .norm = false});
    Prog p(f);
    p.fetch_cf(CF_VTX, v);
    p.fetch_cf(CF_TEX, tx);
    vs_end(p, 1);
    e.run(p);
    e.no_errors();
    near(e.gf(0, 1, 0), -1.0f, "8_8_8_8 snorm 0x81");
    near(e.gf(0, 1, 1), 1.0f, "8_8_8_8 snorm 0x7f");
    near(e.gf(0, 1, 3), -1.0f, "8_8_8_8 snorm 0x80 clamps to -1");
    check(e.g(0, 2, 0) == uint32_t(-127) && e.g(0, 2, 3) == uint32_t(-128), "8_8_8_8 signed INT raw");
    near(e.gf(0, 3, 0), 1.0f, "2_10_10_10 x");
    near(e.gf(0, 3, 2), 512.0f / 1023, "2_10_10_10 z");
    near(e.gf(0, 3, 3), 1.0f, "2_10_10_10 w");
    near(e.gf(0, 4, 0), 1.5f, "16_16_FLOAT x");
    near(e.gf(0, 4, 1), -2.0f, "16_16_FLOAT y");
    near(e.gf(0, 4, 3), 1.0f, "missing W reads 1.0");
    near(e.gf(0, 5, 0), 1.0f, "ENDIAN_SWAP 8IN32");
    near(e.gf(0, 6, 1), 127.0f, "8_8_8_8 SCALED");
    near(e.gf(0, 8, 0), 0.0f, "5_6_5 texel 1 x");
    near(e.gf(0, 8, 1), 1.0f, "5_6_5 texel 1 y");
    near(e.gf(0, 8, 2), 0.0f, "5_6_5 texel 1 z");
}

void test_lod_bias(Family f)
{
    ctx = std::string(fam_name(f)) + " SAMPLE_LB / LOD_BIAS";
    Env e(f, false, 2);
    fill_tex(e);
    sampler(&e.smp[0], 0, 0, 0, 1);
    for (uint32_t i = 0; i < 2; ++i) {
        e.g(i, 0, 0) = fu(2.5f / 8);
        e.g(i, 0, 1) = fu(2.5f / 8);
        e.g(i, 0, 3) = fu(float(i));
    }
    std::vector<uint32_t> t;
    tex(t, {.op = 18, .dst = 1});
    tex(t, {.op = 16, .dst = 2, .bias = 32});
    Prog p(f);
    p.fetch_cf(CF_TEX, t);
    vs_end(p, 1);
    e.run(p);
    e.no_errors();
    near(e.gf(0, 1, 2), 0.0f, "SAMPLE_LB bias 0 stays on level 0");
    near(e.gf(1, 1, 2), 80.0f / 255, "SAMPLE_LB bias 1 selects level 1");
    near(e.gf(0, 2, 2), 160.0f / 255, "instruction LOD_BIAS 2.0 selects level 2");
}

} // namespace

// Packed float, shared exponent and BC4/BC5 decoders against values of EXT_packed_float, EXT_texture_shared_exponent and RGTC
void test_packed_decode()
{
    using sqi::ufloat_value, sqi::ufloat_bits, sqi::convert, sqi::fmt_info, sqi::Conv, sqi::bc_texel;
    ctx = "packed decode";
    near(ufloat_value(15u << 6, 6), 1.0f, "11-bit float 1.0");
    near(ufloat_value(1, 6), std::ldexp(1.0f, -20), "11-bit denormal", 0);
    near(ufloat_value(30u << 5 | 31, 5), 64512.0f, "10-bit float max");
    check(std::isinf(ufloat_value(31u << 6, 6)) && std::isnan(ufloat_value(31u << 6 | 1, 6)), "11-bit Inf and NaN");
    check(ufloat_bits(1.0, 6) == 15u << 6 && ufloat_bits(-2.0, 6) == 0 && ufloat_bits(1e9, 6) == (31u << 6) - 1, "11-bit encode");
    check(ufloat_bits(1.0 + 1.0 / 128, 6) == 15u << 6 && ufloat_bits(1.0 + 3.0 / 128, 6) == (15u << 6 | 2), "11-bit ties to even");
    check(ufloat_bits(std::ldexp(1.0, -20), 6) == 1 && ufloat_bits(std::ldexp(63.0, -20), 6) == 63, "11-bit denormal encode");
    uint8_t px[4];
    const uint32_t v = 256u | 128u << 9 | 0u << 18 | 16u << 27; // 256, 128, 0 at 2^(16 - 15 - 9)
    abi::wr_le32(px, v);
    uint32_t out[4];
    std::string why;
    check(convert(fmt_info(43), px, Conv{}, out, why), "5_9_9_9 converts");
    near(uf(out[0]), 1.0f, "5_9_9_9 red"), near(uf(out[1]), 0.5f, "5_9_9_9 green"), near(uf(out[2]), 0.0f, "5_9_9_9 blue");
    abi::wr_le32(px, 15u << 6 | (14u << 6) << 11 | (16u << 5) << 22);
    check(convert(fmt_info(22), px, Conv{}, out, why), "10_11_11_FLOAT converts");
    near(uf(out[0]), 1.0f, "10_11_11_FLOAT red"), near(uf(out[1]), 0.5f, "green"), near(uf(out[2]), 2.0f, "blue");
    const uint8_t blk[16] = {0x81, 0x7f, 0x08, 0, 0, 0, 0, 0, 200, 100, 0x0a, 0, 0, 0, 0, 0}; // red: texel 0 index 0, texel 1 index 1; green: 2, 1
    float c[4];
    bc_texel(5, blk, 0, 0, c, true);
    near(c[0], -1.0f, "BC5 signed red endpoint 0");
    bc_texel(5, blk, 1, 0, c, true);
    near(c[0], 1.0f, "BC5 signed red endpoint 1");
    bc_texel(5, blk, 0, 0, c, false);
    near(c[0], 129.0f / 255, "BC5 unsigned red"), near(c[1], (6 * 200.0f + 100.0f) / 7 / 255, "BC5 green"), near(c[3], 1.0f, "BC5 alpha");
    bc_texel(4, blk + 8, 0, 0, c, false);
    near(c[0], (6 * 200.0f + 100.0f) / 7 / 255, "BC4 interpolated red"), near(c[1], 0.0f, "BC4 green");
    bc_texel(4, blk + 8, 1, 0, c, false);
    near(c[0], 100.0f / 255, "BC4 endpoint 1");
}

int main()
{
    test_packed_decode();
    for (Family f : {Family::kR600, Family::kR700}) {
        test_alu_groups(f);
        test_read_ports(f);
        test_int_ops(f);
        test_reduce_mova(f);
        test_tex(f);
        test_tex_formats(f);
        test_vtx(f);
        test_kill(f);
        test_branch(f);
        test_loop(f);
        test_errors(f);
        test_dx9_loop(f);
        test_alu_break(f);
        test_kcache(f);
        test_predication(f);
        test_call_temps(f);
        test_formats(f);
        test_lod_bias(f);
    }
    printf("SQ TEST %s (%d checks, %d failed)\n", failed ? "FAIL" : "PASS", checks, failed);
    return failed ? 1 : 0;
}
