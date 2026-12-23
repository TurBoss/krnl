// Host test of the Tegra fragment compiler: programs run in the pipeline model, compared with the IR interpreter
// and with NVIDIA's cgc output
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

// Port of grate's tests/grate_fp_test.cpp: the NIR builder shaders are built as krnl IR by a builder of the same
// shape, compiled and run by the model of fp_sim.h. Additions: every plain test also runs its shader on the IR
// interpreter, GLSL shaders run on both with random inputs, the NVIDIA reference shaders (argv[1] or FP_ORACLE,
// directory with fs/ and out/) compare program sizes, and known encodings are checked.

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>
#include <dirent.h>

#include "core/shader/glsl.h"
#include "core/shader/interp.h"
#include "drivers/nvidia-tegra/fp/fp.h"

namespace usr { // the allocator of gpu::Vec
void* malloc(size_t n) { return std::malloc(n); }
void free(void* p) { std::free(p); }
} // namespace usr

namespace {

namespace sh = gpu::shader;
namespace ip = gpu::shader::interp;
using namespace fb::tegra::fp;
using sh::Op;
using sh::Sem;
using sh::TexTarget;

std::string cur_test;
int failures = 0, checks = 0, test_fails = 0;

struct Msg {
    std::ostringstream s;
    template <class T> Msg& operator<<(const T& v) {
        s << v;
        return *this;
    }
};

struct Fail {
    const char* file;
    int line;
    std::string what;
    void operator=(const Msg& m) const {
        ++failures, ++test_fails;
        if (test_fails <= 8)
            std::printf("FAIL %s:%d [%s]: %s %s\n", file, line, cur_test.c_str(), what.c_str(), m.s.str().c_str());
    }
};

template <class A, class B> std::string cmp(const A& a, const B& b, bool ok, const char* op, const char* ea, const char* eb) {
    if (ok) return {};
    std::ostringstream s;
    s << ea << " " << op << " " << eb << " (" << a << " vs " << b << ")";
    return s.str();
}

#define FP_BLOCK switch (0) case 0: default:
#define FP_CHECK(ret, cond, what) FP_BLOCK if (++checks, (cond)) ; else ret Fail{__FILE__, __LINE__, what} = Msg()
#define FP_CMP(ret, a, b, op)                                                                                          \
    FP_BLOCK if (const std::string r_ = (++checks, cmp((a), (b), (a)op(b), #op, #a, #b)); r_.empty()) ; else ret Fail{__FILE__, __LINE__, r_} = Msg()
#define EXPECT_TRUE(c) FP_CHECK(, (c), #c)
#define EXPECT_FALSE(c) FP_CHECK(, !(c), "!" #c)
#define ASSERT_TRUE(c) FP_CHECK(return, (c), #c)
#define ADD_FAILURE() FP_CHECK(, false, "failure:")
#define EXPECT_EQ(a, b) FP_CMP(, a, b, ==)
#define EXPECT_LE(a, b) FP_CMP(, a, b, <=)
#define EXPECT_LT(a, b) FP_CMP(, a, b, <)
#define EXPECT_GE(a, b) FP_CMP(, a, b, >=)
#define EXPECT_GT(a, b) FP_CMP(, a, b, >)
#define ASSERT_EQ(a, b) FP_CMP(return, a, b, ==)
#define ASSERT_LT(a, b) FP_CMP(return, a, b, <)
#define ASSERT_GE(a, b) FP_CMP(return, a, b, >=)
#define EXPECT_NEAR(a, b, t) FP_CMP(, std::fabs(double(a) - double(b)), double(t), <=) << "value " << (a) << " expected " << (b) << ": "

} // namespace

#include "fp_sim.h"

namespace {

using sim::FpSim;

// fx10 quantization of the colour store, the tolerance unit of the ported tests
const float fx10_tol = 1.0f / 256 + 1e-6f;
// the cross-check with the IR interpreter adds the fp20 rounding, 13 bit mantissa, of a few operations
const float fp20_rel = 1.0f / 1024;

uint64_t nop_words_seen = 0;

// One operand of the builder: a vector of n components of an IR source
struct Def {
    sh::Src s;
    uint8_t n = 0;
};

// IR counterpart of the nir_builder calls of the original tests
struct Builder {
    sh::Module m;
    uint32_t next_generic = 0, cbuf_vec4s = 0;

    Builder() { m.stage = sh::Stage::kFragment; }

    static uint8_t mask(uint8_t n) { return uint8_t((1u << n) - 1); }
    // components past the def's size repeat its last one (nir_builder broadcasts scalars)
    static sh::Src wide(const Def& d) {
        sh::Src s = d.s;
        uint8_t c[4];
        for (uint8_t i = 0; i < 4; ++i) c[i] = sh::swz_comp(d.s.swizzle, i < d.n ? i : uint8_t(d.n - 1));
        s.swizzle = sh::swz(c[0], c[1], c[2], c[3]);
        return s;
    }
    Def op(Op o, uint8_t n, const Def& a, const Def& b = {}, const Def& c = {}, bool sat = false) {
        const uint32_t r = m.temp();
        sh::Dst d = sh::rdst(r, mask(n));
        d.sat = sat;
        m.emit(o, d, a.n ? wide(a) : sh::Src{}, b.n ? wide(b) : sh::Src{}, c.n ? wide(c) : sh::Src{});
        return {sh::rsrc(r), n};
    }
    static uint8_t width(const Def& a, const Def& b) { return a.n > b.n ? a.n : b.n; }

    Def varying(uint8_t comps, uint32_t* slot, bool flat = false) {
        const uint32_t idx = next_generic++;
        const uint32_t i = m.input(Sem::kGeneric, uint8_t(idx), flat ? sh::Interp::kFlat : sh::Interp::kSmooth, mask(comps));
        *slot = semantic(Sem::kGeneric, idx);
        return {sh::isrc(i), comps};
    }
    Def input(Sem sem, uint8_t index, uint8_t comps) { return {sh::isrc(m.input(sem, index, sh::Interp::kSmooth, mask(comps))), comps}; }
    Def uniform(uint8_t comps, uint32_t dword) {
        const uint8_t c0 = uint8_t(dword % 4);
        uint8_t c[4];
        for (uint8_t i = 0; i < 4; ++i) c[i] = uint8_t(c0 + i < 4 ? c0 + i : 3);
        if (dword / 4 + 1 > cbuf_vec4s) cbuf_vec4s = dword / 4 + 1;
        return {sh::csrc(0, dword / 4, sh::swz(c[0], c[1], c[2], c[3])), comps};
    }
    Def imm_vec(float x, float y, float z, float w, uint8_t n) { return {sh::msrc(m.imm_f(x, y, z, w)), n}; }
    Def imm_float(float x) { return imm_vec(x, x, x, x, 1); }
    Def imm_vec2(float x, float y) { return imm_vec(x, y, y, y, 2); }
    Def imm_vec3(float x, float y, float z) { return imm_vec(x, y, z, z, 3); }
    Def imm_vec4(float x, float y, float z, float w) { return imm_vec(x, y, z, w, 4); }
    Def imm_u(uint32_t x) { return {sh::msrc(m.imm_u(x, x, x, x)), 1}; }

    static Def channel(const Def& d, uint8_t c) { return {sh::swizzled(d.s, sh::swz_rep(c)), 1}; }
    static Def swizzle(const Def& d, const uint8_t (&c)[4], uint8_t n) { return {sh::swizzled(d.s, sh::swz(c[0], c[1], c[2], c[3])), n}; }
    static Def channels(const Def& d, uint8_t mask) {
        uint8_t c[4] = {}, n = 0;
        for (uint8_t i = 0; i < 4; ++i)
            if (mask & (1u << i)) c[n++] = i;
        for (uint8_t i = n; i < 4; ++i) c[i] = c[n - 1];
        return swizzle(d, c, n);
    }
    static Def trim(const Def& d, uint8_t n) { return {d.s, n}; }
    Def vec4(const Def& a, const Def& b, const Def& c, const Def& d) {
        const uint32_t r = m.temp();
        const Def* v[4] = {&a, &b, &c, &d};
        for (uint8_t i = 0; i < 4; ++i) m.emit(Op::kMov, sh::rdst(r, uint8_t(1u << i)), sh::swizzled(v[i]->s, sh::swz_rep(0)));
        return {sh::rsrc(r), 4};
    }

    Def fmul(const Def& a, const Def& b) { return op(Op::kMul, width(a, b), a, b); }
    Def fadd(const Def& a, const Def& b) { return op(Op::kAdd, width(a, b), a, b); }
    Def fsub(const Def& a, const Def& b) { return fadd(a, fneg(b)); }
    Def ffma(const Def& a, const Def& b, const Def& c) { const uint8_t n = width(a, b);
        return op(Op::kMad, n > c.n ? n : c.n, a, b, c); }
    Def fmin(const Def& a, const Def& b) { return op(Op::kMin, width(a, b), a, b); }
    Def fmax(const Def& a, const Def& b) { return op(Op::kMax, width(a, b), a, b); }
    Def fdiv(const Def& a, const Def& b) { return op(Op::kDiv, width(a, b), a, b); }
    Def fmul_imm(const Def& a, float k) { return fmul(a, imm_float(k)); }
    Def fadd_imm(const Def& a, float k) { return fadd(a, imm_float(k)); }
    Def fsub_imm(float k, const Def& a) { return fadd(imm_float(k), fneg(a)); }
    static Def fneg(const Def& a) { return {sh::neg(a.s), a.n}; }
    Def fsat(const Def& a) { return op(Op::kMov, a.n, a, {}, {}, true); }
    Def frcp(const Def& a) { return op(Op::kRcp, a.n, a); }
    Def fsqrt(const Def& a) { return op(Op::kSqrt, a.n, a); }
    Def fexp2(const Def& a) { return op(Op::kExp2, a.n, a); }
    Def ffract(const Def& a) { return op(Op::kFract, a.n, a); }
    Def fpow(const Def& a, const Def& b) { return op(Op::kPow, width(a, b), a, b); }
    Def ddx(const Def& a) { return op(Op::kDdx, a.n, a); }
    Def ddy(const Def& a) { return op(Op::kDdy, a.n, a); }
    Def fdot(const Def& a, const Def& b) {
        const uint8_t n = width(a, b);
        const Def d = op(n == 2 ? Op::kDp2 : n == 3 ? Op::kDp3 : Op::kDp4, 1, a, b);
        return channel(d, 0);
    }
    Def normalize(const Def& a) { return fmul(a, op(Op::kRsq, 1, fdot(a, a))); }
    // NIR's float comparisons give 1.0 / 0.0 (slt), booleans ~0 / 0 (flt and the others)
    Def slt(const Def& a, const Def& b) { return op(Op::kAnd, width(a, b), op(Op::kSlt, width(a, b), a, b), imm_u(0x3f800000)); }
    Def flt(const Def& a, const Def& b) { return op(Op::kSlt, width(a, b), a, b); }
    Def fge(const Def& a, const Def& b) { return op(Op::kSge, width(a, b), a, b); }
    Def fneu(const Def& a, const Def& b) { return op(Op::kSne, width(a, b), a, b); }
    Def ior(const Def& a, const Def& b) { return op(Op::kOr, width(a, b), a, b); }
    Def iadd_imm(const Def& a, uint32_t k) { return op(Op::kIAdd, a.n, a, imm_u(k)); }
    Def i2f(const Def& a) { return op(Op::kI2F, a.n, a); }
    Def b2f(const Def& a) { return op(Op::kAnd, a.n, a, imm_u(0x3f800000)); }
    Def imm_false() { return imm_u(0); }
    Def bcsel(const Def& c, const Def& a, const Def& b) { return op(Op::kSel, width(a, b), c, a, b); }
    Def fcsel(const Def& c, const Def& a, const Def& b) { return bcsel(c, a, b); }
    void terminate_if(const Def& c) { m.emit(Op::kKill, {}, wide(c)); }

    Def texture(uint8_t unit, const Def& coord, const Def* bias = nullptr, TexTarget t = TexTarget::k2D) {
        if (coord.n == 3 && t == TexTarget::k2D) t = TexTarget::kCube;
        m.sampler(unit, t);
        const uint32_t r = m.temp();
        sh::Inst& i = m.emit(bias ? Op::kTxb : Op::kTex, sh::rdst(r), wide(coord), bias ? wide(*bias) : sh::Src{});
        i.unit = unit, i.target = t;
        return {sh::rsrc(r), 4};
    }
    // coordinates divided by v.w
    Def texture_proj(uint8_t unit, const Def& v) {
        m.sampler(unit, TexTarget::k2D);
        const uint32_t r = m.temp();
        sh::Inst& i = m.emit(Op::kTxp, sh::rdst(r), wide(v));
        i.unit = unit, i.target = TexTarget::k2D;
        return {sh::rsrc(r), 4};
    }
    void output(const Def& color, int cbuf = -1) {
        if (cbuf < 0) m.color0_all = true;
        const uint32_t o = m.output(Sem::kColor, uint8_t(cbuf < 0 ? 0 : cbuf));
        m.emit(Op::kMov, sh::odst(o), wide(color));
    }
    bool finish() {
        if (cbuf_vec4s) m.cbuf(0, cbuf_vec4s);
        return !m.failed();
    }
};

void tex_model(void*, const ip::TexReq& r) {
    for (uint32_t l = 0; l < ip::kLanes; ++l) {
        float c[4];
        for (uint32_t k = 0; k < 4; ++k) std::memcpy(&c[k], &r.src[0]->v[k][l], 4);
        if (r.op == Op::kTxp) c[0] /= c[3], c[1] /= c[3];
        for (uint32_t k = 0; k < 4; ++k) {
            const float v = FpSim::tex_lane(r.unit, c[0], c[1], k);
            std::memcpy(&r.dst->v[k][l], &v, 4);
        }
    }
}

// Runs fs on the interpreter for the four pixels of a quad (lane x + 2 y) with the inputs of the simulations;
// out[o][lane][c] of FS outputs kColor o, alive: lanes not killed
bool interp_run(const sh::Module& fs, const std::vector<const FpSim*>& px, float (*out)[4][4], uint32_t nout, uint32_t& alive) {
    ip::Program* p = ip::create(fs);
    if (!p) return false;
    auto m = std::make_unique<ip::Machine>();
    if (!m->bind(p)) return ip::destroy(p), false;
    m->set_tex(tex_model, nullptr);
    const std::vector<float>& u = px[0]->uniforms;
    if (!u.empty()) m->set_cbuf(0, reinterpret_cast<const uint8_t*>(u.data()), u.size() * 4);
    const ip::Info& info = ip::info(p);
    for (uint32_t i = 0; i < info.inputs; ++i) {
        const sh::Io& io = ip::input(p, i);
        for (uint32_t l = 0; l < 4; ++l) {
            const FpSim& s = *px[l < px.size() ? l : 0];
            float v[4];
            uint32_t bits[4];
            if (io.sem == Sem::kFragCoord) {
                const float w = s.input(semantic(Sem::kPosition, 0), 3);
                v[0] = s.posx - 8192.0f + 0.5f, v[1] = s.posy - 8192.0f + 0.5f, v[2] = s.depth, v[3] = w ? 1.0f / w : 1.0f;
            } else if (io.sem == Sem::kFrontFace) {
                const uint32_t b = s.face > 0.0f ? ~0u : 0u;
                std::memcpy(v, &b, 4), v[1] = v[2] = v[3] = 0.0f;
            } else {
                for (uint32_t c = 0; c < 4; ++c) v[c] = s.input(semantic(io.sem, io.index), c);
            }
            std::memcpy(bits, v, 16);
            for (uint32_t c = 0; c < 4; ++c) m->in(i)->v[c][l] = bits[c];
        }
    }
    alive = m->run(ip::kAllLanes, true);
    for (uint32_t o = 0; o < nout; ++o) {
        const uint32_t r = ip::find_output(p, Sem::kColor, uint8_t(o));
        for (uint32_t l = 0; l < 4; ++l)
            for (uint32_t c = 0; c < 4; ++c) {
                const uint32_t b = r == ~0u ? 0u : m->out(r)->v[c][l];
                std::memcpy(&out[o][l][c], &b, 4);
            }
    }
    ip::destroy(p);
    return true;
}

// the interpreter's value as the colour store holds it
float stored(float v) { return v != v ? 0.0f : std::fmin(std::fmax(v, -2.0f), 511.0f / 256); }

// Colour buffer 0 of the simulated pixels against the interpreter; swz: DW lane of each channel
void cross_check(const sh::Module& fs, const std::vector<const FpSim*>& px, const uint8_t* swz, float tol, const char* what) {
    float out[1][4][4];
    uint32_t alive = 0;
    ASSERT_TRUE(interp_run(fs, px, out, 1, alive)) << what;
    for (uint32_t l = 0; l < px.size(); ++l) {
        EXPECT_EQ(!(alive & (1u << l)), px[l]->killed) << what << ": kill of pixel " << l;
        if (px[l]->killed || !(alive & (1u << l))) continue;
        for (uint32_t c = 0; c < 4; ++c) {
            const float ref = stored(out[0][l][c]);
            EXPECT_NEAR(px[l]->out[swz[c]], ref, tol + fp20_rel * std::fabs(ref)) << what << ": interpreter, pixel " << l << " channel " << c;
        }
    }
}

// Checks of every compiled program: the ALU words decode, NOPs are the canonical word
void check_words(const Program& p) {
    const uint64_t nop = uint64_t(0x000fe7e8) << 32 | 0x3e41f200;
    EXPECT_EQ(p.alu.size() % 8, size_t(0));
    for (size_t k = 0; k + 1 < p.alu.size(); k += 2) {
        const uint64_t w = uint64_t(p.alu[k]) << 32 | p.alu[k + 1];
        nop_words_seen += w == nop;
    }
    EXPECT_EQ(p.pseq.size(), size_t(p.num_exec));
    EXPECT_EQ(p.dw.size(), size_t(p.num_exec));
    EXPECT_EQ(p.tex.size(), size_t(p.num_exec));
    EXPECT_EQ(p.alu_sched.size(), size_t(p.num_exec));
    EXPECT_EQ(p.mfu_sched.size(), size_t(p.num_exec));
    EXPECT_GE(p.consts.size(), size_t(p.num_chunks) * kNumConsts * 2);
    EXPECT_LE(p.num_chunks, kMaxChunks);
}

struct Test {
    const char* name;
    void (*fn)();
};
std::vector<Test>& tests() {
    static std::vector<Test> t;
    return t;
}
struct Reg {
    Reg(const char* n, void (*f)()) { tests().push_back({n, f}); }
};

#define TEST_F(fixture, name)                                                                                          \
    struct T_##name : fixture {                                                                                        \
        void body();                                                                                                   \
    };                                                                                                                 \
    void run_##name() {                                                                                                \
        auto t = std::make_unique<T_##name>();                                                                         \
        t->body();                                                                                                     \
    }                                                                                                                  \
    Reg reg_##name(#name, run_##name);                                                                                 \
    void T_##name::body()

// Test fixture of the original: builder, key and program
struct grate_fp {
    Builder b;
    Key key;
    Program prog;
    Search search;
    bool compiled = false;

    Def varying(uint8_t comps, uint32_t* slot, bool flat = false) { return b.varying(comps, slot, flat); }
    Def uniform(uint8_t comps, uint32_t dword) { return b.uniform(comps, dword); }
    Def texture(uint8_t unit, const Def& coord, const Def* bias = nullptr) { return b.texture(unit, coord, bias); }
    void output(const Def& c, int cbuf = -1) { b.output(c, cbuf); }

    void compile() {
        ASSERT_TRUE(b.finish());
        const char* err = nullptr;
        ASSERT_TRUE(sh::validate(b.m, &err)) << "invalid IR: " << (err ? err : "?");
        const char* why = nullptr;
        compiled = fb::tegra::fp::compile(b.m, key, prog, &why, search);
        ASSERT_TRUE(compiled) << (why ? why : "?");
        check_words(prog);
        if (std::getenv("FP_TEST_DUMP")) {
            gpu::Vec<char> t;
            disassemble(prog, t);
            std::printf("== %s\n%.*s\n", cur_test.c_str(), int(t.size()), t.data());
        }
    }

    // state the interpreter has no part in: blending, colour masks, logic op, sampler state
    bool plain_key() const {
        for (uint32_t i = 0; i < kMaxRts; ++i)
            if (key.rt[i].blend || key.rt[i].colormask != 0xf) return false;
        for (uint32_t u = 0; u < kNumSamplers; ++u)
            for (uint32_t c = 0; c < 4; ++c)
                if (key.tex_swizzle[u][c]) return false;
        for (const sh::Sampler& s : b.m.samplers)
            if (s.target == TexTarget::kCube) return false;
        return !key.logicop && !key.point_smooth && key.aaline < 0;
    }

    void set_blend(abi::PipeFmt fmt, const uint8_t (&swizzle)[4], abi::PipeBlendEq eq, abi::PipeBlendFactor src,
                   abi::PipeBlendFactor dst, uint8_t colormask = 0xf) {
        Rt& rt = key.rt[0];
        std::memcpy(rt.swizzle, swizzle, 4);
        rt.fmt = fmt;
        rt.colormask = colormask;
        rt.blend = true;
        rt.eq_rgb = rt.eq_a = uint8_t(eq);
        rt.src_rgb = rt.src_a = uint8_t(src);
        rt.dst_rgb = rt.dst_a = uint8_t(dst);
    }

    void set_dest(FpSim& sim, const float (&rgba)[4]) {
        for (uint32_t c = 0; c < 4; ++c) sim.dest[key.rt[0].swizzle[c]] = rgba[c];
    }

    void expect_color(FpSim& sim, const float (&expected)[4], float tol) {
        sim.run();
        ASSERT_TRUE(sim.stored);
        for (uint32_t c = 0; c < 4; ++c) EXPECT_NEAR(sim.out[key.rt[0].swizzle[c]], expected[c], tol) << "channel " << c;
        if (plain_key()) cross_check(b.m, {&sim}, key.rt[0].swizzle, tol, "same inputs");
    }
};

using abi::PipeBlendEq;
using abi::PipeBlendFactor;
using abi::PipeFmt;

// Not ported: texture_3d and texture_3d_atlas_level, the Key has no 3D atlas fields (Mesa's GL 3D textures as
// stacked 2D slices)

TEST_F(grate_fp, varying_copy) {
    uint32_t slot;
    output(varying(4, &slot));
    compile();

    FpSim sim(prog);
    sim.inputs = {{slot, {0.25f, 0.5f, 0.75f, 1.0f}}};
    expect_color(sim, {0.25f, 0.5f, 0.75f, 1.0f}, fx10_tol);
}

// krnl IR has no precision: the fx10 varying is a clamped vertex colour
TEST_F(grate_fp, lowp_varying_copy_bgra) {
    const uint8_t bgra[4] = {2, 1, 0, 3};
    std::memcpy(key.rt[0].swizzle, bgra, 4);
    key.clamped_colors = true;
    output(b.input(Sem::kColor, 0, 4));
    compile();
    bool fx10 = false;
    for (const Varying& v : prog.varyings) fx10 |= v.type == Tram::kFx10Low || v.type == Tram::kFx10High;
    EXPECT_TRUE(fx10) << "clamped colours interpolate as fx10";

    FpSim sim(prog);
    sim.inputs = {{semantic(Sem::kColor, 0), {0.1f, 0.2f, 0.3f, 0.4f}}};
    expect_color(sim, {0.1f, 0.2f, 0.3f, 0.4f}, 2 * fx10_tol);
}

TEST_F(grate_fp, uniform_color) {
    output(uniform(4, 4));
    compile();

    FpSim sim(prog);
    sim.uniforms = {0, 0, 0, 0, 0.6f, 0.4f, 0.2f, 1.0f};
    expect_color(sim, {0.6f, 0.4f, 0.2f, 1.0f}, fx10_tol);
}

TEST_F(grate_fp, texture) {
    uint32_t slot;
    Def t = varying(2, &slot);
    output(texture(0, t));
    compile();

    FpSim sim(prog);
    sim.inputs = {{slot, {0.5f, 0.25f}}};
    expect_color(sim, {0.5f, 0.25f, 0.125f, 0.25f}, fx10_tol);
}

// piglit zero-tex-coord: constant coordinates are no values to place
TEST_F(grate_fp, texture_constant_coord) {
    output(texture(0, b.imm_vec2(0.5f, 0.25f)));
    compile();

    FpSim sim(prog);
    expect_color(sim, {0.5f, 0.25f, 0.125f, 0.25f}, fx10_tol);
}

TEST_F(grate_fp, texture_modulate) {
    uint32_t ts, cs;
    Def t = varying(2, &ts);
    Def c = varying(4, &cs);
    output(b.fmul(texture(0, t), c));
    compile();

    FpSim sim(prog);
    sim.inputs = {{ts, {0.5f, 0.75f}}, {cs, {1.0f, 0.5f, 0.5f, 1.0f}}};
    expect_color(sim, {0.5f, 0.375f, 0.1875f, 0.25f}, 2 * fx10_tol);
}

TEST_F(grate_fp, mad_uniform) {
    uint32_t as, bs;
    Def a = varying(4, &as);
    Def c = varying(4, &bs);
    output(b.ffma(a, uniform(4, 0), c));
    compile();

    FpSim sim(prog);
    sim.inputs = {{as, {0.5f, 0.25f, 1.0f, 0.5f}}, {bs, {0.1f, 0.2f, 0.3f, 0.4f}}};
    sim.uniforms = {0.5f, 1.0f, 0.25f, 0.5f};
    expect_color(sim, {0.35f, 0.45f, 0.55f, 0.65f}, fx10_tol);
}

TEST_F(grate_fp, normalize_dot) {
    uint32_t ns;
    Def n = varying(3, &ns);
    Def l = uniform(3, 0);
    Def d = b.fmax(b.fdot(b.normalize(n), l), b.imm_float(0.0f));
    output(b.vec4(d, d, d, b.imm_float(1.0f)));
    compile();

    FpSim sim(prog);
    sim.inputs = {{ns, {0.0f, 3.0f, 4.0f}}};
    sim.uniforms = {0.0f, 0.6f, 0.8f};
    expect_color(sim, {1.0f, 1.0f, 1.0f, 1.0f}, 2 * fx10_tol);
}

TEST_F(grate_fp, constants) {
    uint32_t as;
    Def a = varying(4, &as);
    output(b.ffma(a, b.imm_vec4(0.25f, 0.5f, 2.0f, 3.0f), b.imm_float(0.125f)));
    compile();

    FpSim sim(prog);
    sim.inputs = {{as, {1.0f, 1.0f, 0.25f, 0.25f}}};
    expect_color(sim, {0.375f, 0.625f, 0.625f, 0.875f}, fx10_tol);
}

TEST_F(grate_fp, discard) {
    uint32_t cs;
    Def c = varying(4, &cs);
    b.terminate_if(b.flt(Builder::channel(c, 3), b.imm_float(0.5f)));
    output(c);
    compile();
    EXPECT_TRUE(prog.discards);

    FpSim keep(prog);
    keep.inputs = {{cs, {0.1f, 0.2f, 0.3f, 0.75f}}};
    expect_color(keep, {0.1f, 0.2f, 0.3f, 0.75f}, 2 * fx10_tol);
    EXPECT_FALSE(keep.killed);

    FpSim kill(prog);
    kill.inputs = {{cs, {0.1f, 0.2f, 0.3f, 0.25f}}};
    kill.run();
    EXPECT_TRUE(kill.killed);
    cross_check(b.m, {&kill}, key.rt[0].swizzle, fx10_tol, "killed");
}

TEST_F(grate_fp, exp_log_fract) {
    uint32_t vs;
    Def v = varying(3, &vs);
    Def p = b.fpow(v, b.imm_vec3(2.0f, 2.0f, 2.0f));
    output(b.vec4(Builder::channel(p, 0), Builder::channel(p, 1), b.ffract(b.fmul_imm(Builder::channel(v, 2), 3.0f)),
                  b.imm_float(1.0f)));
    compile();

    FpSim sim(prog);
    sim.inputs = {{vs, {0.5f, 0.75f, 0.4f}}};
    expect_color(sim, {0.25f, 0.5625f, 0.2f, 1.0f}, 3 * fx10_tol);
}

TEST_F(grate_fp, register_pressure) {
    uint32_t as, bs, cs;
    Def a = varying(4, &as);
    Def bv = varying(4, &bs);
    Def c = varying(4, &cs);
    Def x = b.ffma(a, uniform(4, 0), bv);
    Def y = b.ffma(bv, uniform(4, 4), c);
    Def z = b.ffma(x, y, b.fmul(a, c));
    output(b.ffma(z, x, y));
    compile();

    const float av[4] = {0.5f, 0.25f, 0.75f, 0.1f}, bvv[4] = {0.2f, 0.4f, 0.1f, 0.3f};
    const float cv[4] = {0.3f, 0.1f, 0.2f, 0.5f};
    const float u0[4] = {0.5f, 0.5f, 0.25f, 1.0f}, u1[4] = {0.25f, 0.5f, 1.0f, 0.5f};
    float expected[4];
    for (uint32_t i = 0; i < 4; ++i) {
        const float xi = av[i] * u0[i] + bvv[i], yi = bvv[i] * u1[i] + cv[i];
        const float zi = xi * yi + av[i] * cv[i];
        expected[i] = zi * xi + yi;
    }

    FpSim sim(prog);
    sim.inputs = {{as, {av[0], av[1], av[2], av[3]}}, {bs, {bvv[0], bvv[1], bvv[2], bvv[3]}}, {cs, {cv[0], cv[1], cv[2], cv[3]}}};
    sim.uniforms = {u0[0], u0[1], u0[2], u0[3], u1[0], u1[1], u1[2], u1[3]};
    expect_color(sim, {expected[0], expected[1], expected[2], expected[3]}, 2 * fx10_tol);
}

// gles-test fs-long: c independent fract chains of n steps, long enough to spill
TEST_F(grate_fp, fract_chains) {
    constexpr uint32_t c = 8, n = 6;
    uint32_t vs;
    Def v = varying(2, &vs);
    Def x[c], sum = b.imm_float(0.0f);
    for (uint32_t i = 0; i < c; ++i) x[i] = b.fadd_imm(b.fmul_imm(Builder::channel(v, 0), 0.5f), 0.03f * float(i));
    for (uint32_t k = 0; k < n; ++k)
        for (uint32_t i = 0; i < c; ++i) x[i] = b.ffract(b.fadd_imm(b.fmul_imm(x[i], 1.37f), 0.11f));
    for (uint32_t i = 0; i < c; ++i) sum = b.fadd(sum, x[i]);
    output(b.vec4(b.fmul_imm(sum, 1.0f / c), x[0], x[1], b.imm_float(1.0f)));
    compile();

    const float u = 40.5f / 64.0f;
    float s = 0.0f, e[c];
    for (uint32_t i = 0; i < c; ++i) {
        e[i] = u * 0.5f + 0.03f * float(i);
        for (uint32_t k = 0; k < n; ++k) e[i] = e[i] * 1.37f + 0.11f, e[i] -= std::floor(e[i]);
        s += e[i];
    }
    FpSim sim(prog);
    sim.inputs = {{vs, {u, 0.0f}}};
    expect_color(sim, {s / c, e[0], e[1], 1.0f}, 8.0f / 255);
}

// more uniform dwords than constant registers: the chunks load their own
TEST_F(grate_fp, uniforms_per_chunk) {
    constexpr uint32_t n = 12;
    uint32_t slot;
    Def v = varying(4, &slot);
    Def acc = b.imm_float(0.0f);
    for (uint32_t k = 0; k < n; ++k) acc = b.fadd(acc, b.fdot(v, uniform(4, 4 * k)));
    output(b.vec4(b.fmul_imm(acc, 1.0f / 16), acc, acc, b.imm_float(1.0f)));
    compile();
    EXPECT_GT(prog.num_chunks, 1u);

    FpSim sim(prog);
    const float in[4] = {0.5f, 0.25f, 0.125f, 0.0625f};
    float sum = 0.0f;
    sim.inputs = {{slot, {in[0], in[1], in[2], in[3]}}};
    for (uint32_t i = 0; i < 4 * n; ++i) {
        const float u = 0.01f * float(i + 1) * ((i & 1) ? -1.0f : 1.0f);
        sim.uniforms.push_back(u);
        sum += u * in[i % 4];
    }
    expect_color(sim, {sum / 16, sum, sum, 1.0f}, 2 * fx10_tol);
}

// piglit varying-packing-simple float array: 15 flat vec4 varyings, each float compared with uniform int i + n,
// green when all match
TEST_F(grate_fp, varying_packing_compare) {
    constexpr uint32_t n = 15;
    uint32_t slot[n];
    Def i = uniform(1, 0);
    Def failed = b.imm_false();
    for (uint32_t k = 0; k < n; ++k) {
        Def v = varying(4, &slot[k], true);
        for (uint8_t c = 0; c < 4 && 4 * k + c < 59; ++c) {
            Def ref = b.i2f(b.iadd_imm(i, 4 * k + c));
            failed = b.ior(failed, b.fneu(Builder::channel(v, c), ref));
        }
    }
    output(b.bcsel(failed, b.imm_vec4(1, 0, 0, 1), b.imm_vec4(0, 1, 0, 1)));
    compile();

    // the linker program has 32 instructions, one per export and TRAM row
    std::set<std::pair<uint32_t, uint32_t>> links;
    for (const Varying& v : prog.varyings) links.insert({v.semantic, v.tram_row});
    EXPECT_LE(links.size(), size_t(kMaxLinks));

    FpSim sim(prog);
    for (uint32_t k = 0; k < n; ++k) sim.inputs.push_back({slot[k], {4.0f * k, 4.0f * k + 1, 4.0f * k + 2, 4.0f * k + 3}});
    sim.uniforms = {0.0f};
    expect_color(sim, {0, 1, 0, 1}, fx10_tol);
    sim.inputs[7].v[2] = 1.0f;
    expect_color(sim, {1, 0, 0, 1}, fx10_tol);
}

// piglit fs-op-mult-mat4-float: 34 uniforms over two chunks, squared residual of a scaled mat4
TEST_F(grate_fp, mat4_scale_residual) {
    Def scale = Builder::channel(uniform(1, 16), 0);
    Def err;
    for (uint32_t c = 0; c < 4; ++c) {
        Def r = b.fsub(b.fmul(uniform(4, 4 * c), scale), uniform(4, 24 + 4 * c));
        for (uint8_t k = 0; k < 4; ++k) {
            Def sq = b.fmul(Builder::channel(r, k), Builder::channel(r, k));
            err = err.n ? b.fadd(err, sq) : sq;
        }
    }
    Def tol = Builder::channel(uniform(1, 20), 0);
    Def ok = b.fge(b.fmul(tol, tol), err);
    output(b.bcsel(ok, b.imm_vec4(0, 1, 0, 1), b.imm_vec4(1, 0, 0, 1)));
    compile();

    FpSim sim(prog);
    const float m[16] = {-1.0f, 1.77f, 0.09f, -0.91f, -0.55f, 0.62f, -0.71f, -1.82f,
                         -1.08f, 0.48f, -1.39f, -1.43f, 1.79f, -1.35f, -1.21f, 0.72f};
    sim.uniforms.assign(40, 0.0f);
    for (uint32_t i = 0; i < 16; ++i) {
        sim.uniforms[i] = m[i];
        sim.uniforms[24 + i] = m[i] * 0.85f;
    }
    sim.uniforms[16] = 0.85f;
    sim.uniforms[20] = 2e-3f;
    expect_color(sim, {0, 1, 0, 1}, fx10_tol);
}

// piglit fs-vec4-const-array-indirect-access-016-elements: a uniform index selects one of 16 vec4 uniforms through
// a tree of compares
Def select_tree(Builder& b, const Def& index, const Def* elems, uint32_t lo, uint32_t n) {
    if (n == 1) return elems[lo];
    const uint32_t half = n / 2;
    Def c = b.slt(index, b.imm_float(float(lo + half)));
    return b.fcsel(c, select_tree(b, index, elems, lo, half), select_tree(b, index, elems, lo + half, n - half));
}

TEST_F(grate_fp, const_array_select_tree) {
    Def index = Builder::channel(uniform(1, 0), 0);
    Def elems[16];
    for (uint32_t i = 0; i < 16; ++i) elems[i] = uniform(4, 4 + 4 * i);
    output(select_tree(b, index, elems, 0, 16));
    compile();

    FpSim sim(prog);
    sim.uniforms.assign(4 + 64, 0.0f);
    for (uint32_t i = 0; i < 16; ++i) {
        sim.uniforms[4 + 4 * i] = i ? 0.1f : 0.0f;
        sim.uniforms[5 + 4 * i] = 1.0f;
        sim.uniforms[6 + 4 * i] = 0.0625f * float(i);
        sim.uniforms[7 + 4 * i] = 1.0f;
    }
    for (uint32_t i : {0u, 1u, 2u, 7u, 8u, 15u}) {
        sim.uniforms[0] = float(i);
        expect_color(sim, {i ? 0.1f : 0.0f, 1.0f, 0.0625f * float(i), 1.0f}, fx10_tol);
    }
}

// piglit glsl-kwin-blur-1: seven weighted lookups, each at its own varying; the hardware sampled one tap at
// another position
TEST_F(grate_fp, kwin_blur_taps) {
    const float w[7] = {0.0242844f, 0.115852f, 0.276001f, 0.167755f, 0.276001f, 0.115852f, 0.0242844f};
    uint32_t slot[7];
    Def sum;
    for (uint32_t i = 0; i < 7; ++i) {
        Def t = varying(2, &slot[i]);
        Def c = b.fmul_imm(texture(0, t), w[i]);
        sum = sum.n ? b.fadd(sum, c) : c;
    }
    output(sum);
    compile();

    FpSim sim(prog);
    float expected[4] = {};
    for (uint32_t i = 0; i < 7; ++i) {
        const float s = 0.1f + 0.11f * float(i), t = 0.9f - 0.12f * float(i);
        sim.inputs.push_back({slot[i], {s, t}});
        expected[0] += w[i] * s;
        expected[1] += w[i] * t;
        expected[2] += w[i] * s * t;
        expected[3] += w[i] * 0.25f;
    }
    expect_color(sim, {expected[0], expected[1], expected[2], expected[3]}, 4 * fx10_tol);
}

// ioq3 GL2 tone mapping (GLSL316): scene and levels texture at the same coordinates, exposure from the levels,
// filmic curve, sqrt
TEST_F(grate_fp, q3_tonemap) {
    uint32_t slot;
    Def t = varying(2, &slot);
    Def color = b.fmul(texture(0, t), uniform(4, 0));
    Def rgb = Builder::trim(color, 3);
    rgb = b.fmul(rgb, rgb);
    Def m = Builder::trim(texture(1, t), 3);
    Def ae = uniform(2, 4), tone = uniform(3, 8);
    Def l = b.fmin(b.fmax(b.fadd_imm(b.fmul_imm(m, 20.0f), -10.0f), Builder::fneg(Builder::channel(ae, 1))),
                   Builder::fneg(Builder::channel(ae, 0)));
    Def inv = b.fmul(Builder::channel(tone, 1), b.fexp2(Builder::fneg(Builder::channel(l, 1))));
    Def x = b.fmax(b.imm_float(0.0f), b.fsub(b.fmul(rgb, inv), Builder::channel(tone, 0)));
    Def num = b.fadd_imm(b.fmul(x, b.fadd_imm(b.fmul_imm(x, 0.22f), 0.03f)), 0.002f);
    Def den = b.fadd_imm(b.fmul(x, b.fadd_imm(b.fmul_imm(x, 0.22f), 0.3f)), 0.06f);
    Def f = b.fadd_imm(b.fdiv(num, den), -0.01f / 0.3f);
    Def o = b.fsqrt(b.fsat(f));
    output(b.vec4(Builder::channel(o, 0), Builder::channel(o, 1), Builder::channel(o, 2), Builder::channel(color, 3)));
    compile();

    FpSim sim(prog);
    const float s = 0.5f, tt = 0.25f;
    sim.inputs = {{slot, {s, tt}}};
    sim.uniforms = {1, 1, 1, 1, -2, 2, 0, 0, 0.05f, 4.0f, 1.0f, 0};
    const float texel[3] = {s, tt, s * tt};
    const float lv = std::min(std::max(texel[1] * 20 - 10, -2.0f), 2.0f), iv = 4.0f * std::exp2(-lv);
    float e[3];
    for (uint32_t i = 0; i < 3; ++i) {
        const float xx = std::max(0.0f, texel[i] * texel[i] * iv - 0.05f);
        const float ff = (xx * (0.22f * xx + 0.03f) + 0.002f) / (xx * (0.22f * xx + 0.3f) + 0.06f) - 0.01f / 0.3f;
        e[i] = std::sqrt(std::min(std::max(ff, 0.0f), 1.0f));
    }
    expect_color(sim, {e[0], e[1], e[2], 0.25f}, 4 * fx10_tol);
}

TEST_F(grate_fp, two_textures) {
    uint32_t s0, s1;
    Def t0 = varying(2, &s0);
    Def t1 = varying(2, &s1);
    output(b.fmul(texture(0, t0), texture(1, t1)));
    compile();

    FpSim sim(prog);
    sim.inputs = {{s0, {0.5f, 1.0f}}, {s1, {1.0f, 0.5f}}};
    expect_color(sim, {0.5f, 0.5f, 0.25f, 0.125f}, 2 * fx10_tol);
}

// rss_glx hyperspace: two textures sampled at the same interpolated coordinates
TEST_F(grate_fp, two_textures_shared_coord) {
    uint32_t s0, s1;
    Def t0 = varying(2, &s0);
    Def t1 = varying(2, &s1);
    Def a = b.fmul(texture(0, t0), texture(1, t0));
    Def c = b.fmul(texture(0, t1), texture(1, t1));
    output(b.fadd(a, c));
    compile();
    if (!compiled) return;

    FpSim sim(prog);
    sim.inputs = {{s0, {0.5f, 0.25f}}, {s1, {0.25f, 0.5f}}};
    // lanes s, t, s*t, 0.25 * (sampler + 1)
    float e[4];
    const float st[2][2] = {{0.5f, 0.25f}, {0.25f, 0.5f}};
    for (uint32_t i = 0; i < 4; ++i) {
        e[i] = 0;
        for (uint32_t k = 0; k < 2; ++k) {
            const float l0 = i == 0 ? st[k][0] : i == 1 ? st[k][1] : i == 2 ? st[k][0] * st[k][1] : 0.25f;
            const float l1 = i == 0 ? st[k][0] : i == 1 ? st[k][1] : i == 2 ? st[k][0] * st[k][1] : 0.5f;
            e[i] += l0 * l1;
        }
    }
    expect_color(sim, {e[0], e[1], e[2], e[3]}, 4 * fx10_tol);
}

// rss_glx hyperspace: two textures at t and at 3 t, blended, vertex colour, fog
TEST_F(grate_fp, hyperspace_blend_fog) {
    uint32_t st, sf;
    Def t = varying(4, &st);
    Def col = b.input(Sem::kColor, 0, 4);
    Def fog = varying(1, &sf);
    key.clamped_colors = true;
    Def t0 = Builder::channels(t, 0x3);
    Def t1 = Builder::channels(b.fmul_imm(t, 3.0f), 0x3);
    Def a0 = texture(0, t0), a1 = texture(1, t0);
    Def m0 = b.fadd(a0, b.fmul(Builder::channel(col, 3), b.fsub(a1, a0)));
    Def b0 = texture(0, t1), b1 = texture(1, t1);
    Def m1 = b.fadd(b0, b.fmul(Builder::channel(col, 3), b.fsub(b1, b0)));
    Def r = b.fadd(b.fmul(b.fmul_imm(m1, 0.5f), b.fmul(col, col)), b.fmul(m0, col));
    r = b.vec4(Builder::channel(r, 0), Builder::channel(r, 1), Builder::channel(r, 2), b.imm_float(1.0f));
    Def fc = uniform(4, 4);
    output(b.fadd(fc, b.fmul(fog, b.fsub(r, fc))));
    compile();
}

// textureCube as NVIDIA's cgc: rcp r10 with the s, t scaling, then tex r0, r1
void expect_cube_lookup(const Program& prog, bool bias) {
    bool found = false;
    for (uint32_t e = 0; e < prog.num_exec; ++e) {
        if (prog.tex[e] != (bias ? 0x1400u : 0x400u) || !prog.mfu_sched[e]) continue;
        const uint32_t m = prog.mfu_sched[e] >> 2;
        found |= prog.mfu[m * 2] == 0x28689402 && prog.mfu[m * 2 + 1] == 0;
    }
    EXPECT_TRUE(found);
}

TEST_F(grate_fp, cube_lookup) {
    uint32_t st;
    Def t = varying(3, &st);
    output(b.fadd(texture(0, t), texture(1, Builder::channels(t, 0x3))));
    compile();
    ASSERT_TRUE(compiled);
    expect_cube_lookup(prog, false);
}

TEST_F(grate_fp, cube_lookup_bias) {
    uint32_t st;
    Def t = varying(3, &st);
    Def bias = b.imm_float(1.0f);
    output(texture(0, b.fmul_imm(t, 2.0f), &bias));
    compile();
    ASSERT_TRUE(compiled);
    expect_cube_lookup(prog, true);
}

TEST_F(grate_fp, dependent_texture) {
    uint32_t ts;
    Def t = varying(2, &ts);
    Def coord = b.ffma(t, b.imm_vec2(2.0f, 2.0f), uniform(2, 0));
    output(texture(0, coord));
    compile();

    FpSim sim(prog);
    sim.inputs = {{ts, {0.125f, 0.25f}}};
    sim.uniforms = {0.25f, -0.25f};
    expect_color(sim, {0.5f, 0.25f, 0.125f, 0.25f}, fx10_tol);
}

// tyrquake warp: a texture result offsets the coordinate of the second lookup
void warp_fog_expected(const float t0[2], const float t1[2], float fogc, bool warp, bool fog, const float env0w,
                       const float env1[4], float density, const float fogcol[4], float out[4]) {
    const float c1[4] = {t1[0], t1[1], t1[0] * t1[1], 0.5f};
    const float s = warp ? c1[0] * env0w + t0[0] : t0[0];
    const float t = warp ? c1[1] * env0w + t0[1] : t0[1];
    const float c0[4] = {s, t, s * t, 0.25f};
    float col[4];
    for (uint32_t i = 0; i < 4; ++i) col[i] = c0[i] * env1[i];
    const float f = fog ? std::exp2(-(fogc * density) * (fogc * density)) : 1.0f;
    for (uint32_t i = 0; i < 3; ++i) out[i] = fogcol[i] * (1 - f) + col[i] * f;
    out[3] = col[3];
}

void warp_fog_test(grate_fp& t, bool warp, bool fog) {
    Builder& b = t.b;
    uint32_t s0, s1 = 0, sf = 0;
    Def t0 = t.varying(4, &s0);
    Def t1 = warp ? t.varying(4, &s1) : Def{};
    Def fc = fog ? t.varying(1, &sf) : Def{};
    Def env0 = t.uniform(4, 0), env1 = t.uniform(4, 4);
    Def coord = t0;
    if (warp) {
        Def c1 = t.texture(1, Builder::channels(t1, 0x3));
        coord = b.fadd(b.fmul(c1, Builder::channel(env0, 3)), t0);
    }
    Def col = b.fmul(t.texture(0, Builder::channels(coord, 0x3)), env1);
    Def rgb = col;
    if (fog) {
        Def fogp = t.uniform(4, 8), fogcol = t.uniform(4, 12);
        Def x = b.fmul(fc, Builder::channel(fogp, 3));
        Def f = b.fexp2(Builder::fneg(b.fmul(x, x)));
        rgb = b.fadd(b.fmul(fogcol, b.fsub_imm(1.0f, f)), b.fmul(col, f));
    }
    t.output(b.vec4(Builder::channel(rgb, 0), Builder::channel(rgb, 1), Builder::channel(rgb, 2), Builder::channel(col, 3)));
    t.compile();
    if (!t.compiled) return;

    const float t0v[2] = {0.25f, 0.375f}, t1v[2] = {0.5f, 0.25f}, fogc = 3.0f;
    const float env0w = 0.125f, env1v[4] = {1.0f, 0.5f, 1.0f, 1.0f};
    const float density = 0.125f, fogcol[4] = {0.5f, 0.25f, 0.75f, 1.0f};
    float expected[4];
    warp_fog_expected(t0v, t1v, fogc, warp, fog, env0w, env1v, density, fogcol, expected);

    FpSim sim(t.prog);
    sim.inputs = {{s0, {t0v[0], t0v[1], 0, 1}}};
    if (warp) sim.inputs.push_back({s1, {t1v[0], t1v[1], 0, 1}});
    if (fog) sim.inputs.push_back({sf, {fogc}});
    sim.uniforms = {0, 0, 0, env0w, env1v[0], env1v[1], env1v[2], env1v[3], 0, 0, 0, density, fogcol[0], fogcol[1], fogcol[2], fogcol[3]};
    t.expect_color(sim, {expected[0], expected[1], expected[2], expected[3]}, 4 * fx10_tol);
}

TEST_F(grate_fp, warp_texture) { warp_fog_test(*this, true, false); }

TEST_F(grate_fp, exp2_fog) { warp_fog_test(*this, false, true); }

TEST_F(grate_fp, warp_texture_exp2_fog) { warp_fog_test(*this, true, true); }

// Mesa's fixed function: texture with a projector source (IR Txp), the MFU of the TEX slot divides
TEST_F(grate_fp, native_projective_lookups) {
    uint32_t slot[2];
    Def t[2];
    for (uint8_t i = 0; i < 2; ++i) t[i] = b.texture_proj(i, varying(4, &slot[i]));
    output(b.fmul(t[0], t[1]));
    // the shortest program (full search) has no projection instructions
    search.full = true;
    compile();
    ASSERT_TRUE(compiled);
    EXPECT_LE(prog.num_exec, 4u) << "projective lookups need no extra instructions";

    FpSim sim(prog);
    sim.inputs = {{slot[0], {1.0f, 1.5f, 0.0f, 2.0f}}, {slot[1], {0.5f, 1.0f, 0.0f, 4.0f}}};
    // lanes s, t, s * t, 0.25 * (sampler + 1) of (0.5, 0.75) and (0.125, 0.25)
    expect_color(sim, {0.5f * 0.125f, 0.75f * 0.25f, 0.375f * 0.03125f, 0.25f * 0.5f}, 4 * fx10_tol);
}

// tyrquake multitexture: three projective lookups, 2x modulate, decal by alpha
TEST_F(grate_fp, three_projective_textures) {
    uint32_t slot[3];
    Def tex[3];
    for (uint8_t i = 0; i < 3; ++i) {
        Def v = varying(4, &slot[i]);
        Def q = b.frcp(Builder::channel(v, 3));
        tex[i] = texture(i, b.fmul(Builder::channels(v, 0x3), q));
    }
    Def c = uniform(4, 0);
    Def m = b.fmul(tex[0], c);
    m = b.vec4(Builder::channel(m, 0), Builder::channel(m, 1), Builder::channel(m, 2), Builder::channel(c, 3));
    Def m2 = b.fmul(m, tex[1]);
    m2 = b.vec4(Builder::channel(m2, 0), Builder::channel(m2, 1), Builder::channel(m2, 2),
                b.fmul(Builder::channel(tex[1], 3), Builder::channel(c, 3)));
    Def sat = b.fsat(b.fmul(m2, b.imm_vec4(2, 2, 2, 1)));
    Def d = b.fadd(sat, b.fmul(Builder::channel(tex[2], 3), b.fsub(tex[2], sat)));
    output(b.vec4(Builder::channel(d, 0), Builder::channel(d, 1), Builder::channel(d, 2), Builder::channel(sat, 3)));
    compile();
    if (!compiled) return;

    // coordinates divided by w = 2
    const float st[3][2] = {{0.5f, 0.75f}, {0.25f, 0.5f}, {0.75f, 0.25f}};
    const float cv[4] = {1.0f, 0.5f, 1.0f, 1.0f};
    float t[3][4], expected[4], sv[4];
    for (uint32_t i = 0; i < 3; ++i) {
        t[i][0] = st[i][0];
        t[i][1] = st[i][1];
        t[i][2] = st[i][0] * st[i][1];
        t[i][3] = 0.25f * float(i + 1);
    }
    for (uint32_t i = 0; i < 4; ++i) {
        const float mi = i < 3 ? t[0][i] * cv[i] : cv[3];
        const float m2i = i < 3 ? mi * t[1][i] : t[1][3] * cv[3];
        sv[i] = std::fmin(std::fmax(m2i * (i < 3 ? 2.0f : 1.0f), 0.0f), 1.0f);
    }
    for (uint32_t i = 0; i < 3; ++i) expected[i] = sv[i] + t[2][3] * (t[2][i] - sv[i]);
    expected[3] = sv[3];

    FpSim sim(prog);
    for (uint32_t i = 0; i < 3; ++i) sim.inputs.push_back({slot[i], {2 * st[i][0], 2 * st[i][1], 0, 2}});
    sim.uniforms = {cv[0], cv[1], cv[2], cv[3]};
    expect_color(sim, {expected[0], expected[1], expected[2], expected[3]}, 4 * fx10_tol);
}

TEST_F(grate_fp, texture_bias) {
    uint32_t ts;
    Def t = varying(2, &ts);
    Def bias = Builder::channel(uniform(1, 0), 0);
    output(texture(0, t, &bias));
    compile();

    FpSim sim(prog);
    sim.inputs = {{ts, {0.25f, 0.5f}}};
    sim.uniforms = {1.0f};
    expect_color(sim, {0.25f, 0.5f, 0.125f, 0.25f}, fx10_tol);
}

TEST_F(grate_fp, texture_bias_computed_coords) {
    uint32_t ts;
    Def t = varying(2, &ts);
    Def bias = Builder::channel(uniform(1, 0), 0);
    output(texture(0, b.fmul_imm(t, 4.0f), &bias));
    compile();
    if (!compiled) return;

    FpSim sim(prog);
    sim.inputs = {{ts, {0.0625f, 0.125f}}};
    sim.uniforms = {1.0f};
    expect_color(sim, {0.25f, 0.5f, 0.125f, 0.25f}, fx10_tol);
}

TEST_F(grate_fp, front_face) {
    Def f = b.b2f(b.input(Sem::kFrontFace, 0, 1));
    output(b.vec4(f, f, f, b.imm_float(1.0f)));
    compile();

    FpSim front(prog);
    front.face = 1.0f;
    expect_color(front, {1.0f, 1.0f, 1.0f, 1.0f}, fx10_tol);

    FpSim back(prog);
    back.face = 0.0f;
    expect_color(back, {0.0f, 0.0f, 0.0f, 1.0f}, fx10_tol);
}

TEST_F(grate_fp, derivatives) {
    uint32_t ts;
    Def t = varying(1, &ts);
    Def u = b.fmul_imm(t, 0.5f);
    output(b.vec4(b.fmul_imm(b.ddx(t), 0.25f), b.fmul_imm(b.ddy(t), 0.125f), b.ddx(u), uniform(1, 0)));
    compile();

    // t = 3 + 2x + 5y over the quad TL, TR, BL, BR
    std::vector<FpSim> px(4, FpSim(prog));
    float quad[4] = {};
    std::vector<FpSim*> ptrs;
    std::vector<const FpSim*> cptrs;
    for (uint32_t i = 0; i < 4; ++i) {
        px[i].inputs = {{ts, {3.0f + 2.0f * float(i & 1) + 5.0f * float(i >> 1)}}};
        px[i].uniforms = {0.75f};
        px[i].quad = quad;
        px[i].quad_pixel = i;
        ptrs.push_back(&px[i]);
        cptrs.push_back(&px[i]);
    }
    FpSim::run_pixels(ptrs);

    for (uint32_t i = 0; i < 4; ++i) {
        ASSERT_TRUE(px[i].stored);
        EXPECT_NEAR(px[i].out[0], 0.5f, fx10_tol) << "pixel " << i;
        EXPECT_NEAR(px[i].out[1], 0.625f, fx10_tol) << "pixel " << i;
        EXPECT_NEAR(px[i].out[2], 1.0f, fx10_tol) << "pixel " << i;
        EXPECT_NEAR(px[i].out[3], 0.75f, fx10_tol) << "uniform next to the quad registers";
    }
    ASSERT_TRUE(compiled);
    for (uint32_t i = 0; i < kNumConsts; i += 8)
        EXPECT_EQ(int(prog.constant(0, i, 0).type), int(ConstType::kUnused)) << "constant " << i;
    cross_check(b.m, cptrs, key.rt[0].swizzle, fx10_tol, "quad");
}

// gl_FragCoord with GL's pixel centres at half integers, y through the driver's constants (the default: top-left
// origin, no flip), w the reciprocal of the interpolated position w (kPosition)
TEST_F(grate_fp, frag_coord) {
    Def fc = b.input(Sem::kFragCoord, 0, 4);
    output(b.vec4(b.fmul_imm(Builder::channel(fc, 0), 1.0f / 16), b.fmul_imm(Builder::channel(fc, 1), 1.0f / 16),
                  Builder::channel(fc, 2), b.fmul_imm(Builder::channel(fc, 3), 0.5f)));
    compile();
    EXPECT_TRUE(prog.zfetch);

    bool tram_t0w = false;
    for (const Varying& v : prog.varyings) tram_t0w |= v.tram_row == 0 && v.tram_comp == 3;
    EXPECT_FALSE(tram_t0w) << "TRAM row 0 w is the position z route";

    FpSim sim(prog);
    sim.posx = 8192.0f + 3.0f;
    sim.posy = 8192.0f + 5.0f;
    sim.depth = 0.6875f;
    sim.inputs = {{semantic(Sem::kPosition, 0), {0.0f, 0.0f, 0.0f, 2.0f}}};
    expect_color(sim, {3.5f / 16, 5.5f / 16, 0.6875f, 0.25f}, fx10_tol);
    // lower left origin of a 20 row framebuffer: y = 100 - y (pipe::coord_rows)
    sim.frag_y[0] = -1.0f, sim.frag_y[1] = 20.0f - 0.5f;
    sim.run();
    EXPECT_NEAR(sim.out[1], (20.0f - 5.5f) / 16, 2 * fx10_tol) << "flipped y";
}

TEST_F(grate_fp, frag_depth_full_range) {
    Def fc = b.input(Sem::kFragCoord, 0, 4);
    output(b.vec4(Builder::channel(fc, 2), b.imm_float(0.0f), b.imm_float(0.0f), b.imm_float(1.0f)));
    compile();

    const float depths[] = {0.0f, 0.25f, 0.4999f, 0.5f, 0.75f, 0.999f};
    for (float d : depths) {
        FpSim sim(prog);
        sim.depth = d;
        expect_color(sim, {d, 0.0f, 0.0f, 1.0f}, fx10_tol);
    }
}

TEST_F(grate_fp, discard_epilogue) {
    uint32_t cs;
    key.late_depth = true;
    key.late_stencil = true;
    Def c = varying(4, &cs);
    b.terminate_if(b.flt(Builder::channel(c, 3), b.imm_float(0.5f)));
    output(c);
    compile();
    EXPECT_TRUE(prog.zfetch);
    EXPECT_GE(prog.alu_buffer_size, 3u);

    FpSim keep(prog);
    keep.inputs = {{cs, {0.1f, 0.2f, 0.3f, 0.75f}}};
    expect_color(keep, {0.1f, 0.2f, 0.3f, 0.75f}, 2 * fx10_tol);
    EXPECT_FALSE(keep.killed);
    EXPECT_EQ(keep.depth_stores, 1u);
    EXPECT_EQ(keep.stencil_stores, 1u);

    FpSim kill(prog);
    kill.inputs = {{cs, {0.1f, 0.2f, 0.3f, 0.25f}}};
    kill.run();
    EXPECT_TRUE(kill.killed);
}

TEST_F(grate_fp, texture_swizzle) {
    uint32_t slot;
    key.tex_swizzle[0][0] = abi::kPipeSwzB + 1;
    key.tex_swizzle[0][2] = abi::kPipeSwzR + 1;
    key.tex_swizzle[0][3] = abi::kPipeSwz1 + 1;
    output(texture(0, varying(2, &slot)));
    compile();

    FpSim sim(prog);
    sim.inputs = {{slot, {0.5f, 0.75f, 0, 0}}};
    // the model's texel is (s, t, s * t, 0.25)
    expect_color(sim, {0.375f, 0.75f, 0.5f, 1.0f}, 2 * fx10_tol);
}

TEST_F(grate_fp, mrt) {
    uint32_t slot;
    key.nr_cbufs = 3;
    Def c = varying(4, &slot);
    output(c, 0);
    output(b.fmul_imm(c, 0.5f), 1);
    output(Builder::swizzle(c, {3, 2, 1, 0}, 4), 2);
    compile();

    FpSim sim(prog);
    sim.inputs = {{slot, {0.2f, 0.4f, 0.6f, 0.8f}}};
    expect_color(sim, {0.2f, 0.4f, 0.6f, 0.8f}, 2 * fx10_tol);
    EXPECT_EQ(sim.stores, 3u);
    const float half[4] = {0.1f, 0.2f, 0.3f, 0.4f}, rev[4] = {0.8f, 0.6f, 0.4f, 0.2f};
    for (uint32_t k = 0; k < 4; ++k) {
        EXPECT_NEAR(sim.out_rt[5][k], half[k], 2 * fx10_tol) << "rt5." << k;
        EXPECT_NEAR(sim.out_rt[6][k], rev[k], 2 * fx10_tol) << "rt6." << k;
    }
}

TEST_F(grate_fp, mrt_eight) {
    uint32_t slot;
    key.nr_cbufs = 8;
    Def c = varying(4, &slot);
    for (uint32_t i = 0; i < 8; ++i) output(b.fmul_imm(c, 1.0f / float(i + 1)), int(i));
    compile();

    FpSim sim(prog);
    sim.inputs = {{slot, {0.8f, 0.4f, 0.2f, 1.0f}}};
    sim.run();
    EXPECT_EQ(sim.stores, 8u);
    for (uint32_t i = 0; i < 8; ++i) {
        const float* o = i ? sim.out_rt[color_rt(i)] : sim.out;
        for (uint32_t k = 0; k < 4; ++k)
            EXPECT_NEAR(o[k], sim.inputs[0].v[k] / float(i + 1), 2 * fx10_tol) << "colour buffer " << i << "." << k;
    }
}

TEST_F(grate_fp, mrt_gl_FragColor_and_blend) {
    uint32_t slot;
    const uint8_t bgra[4] = {2, 1, 0, 3};
    key.nr_cbufs = 2;
    key.rt[0].fmt = PipeFmt::kR8G8B8A8Unorm;
    key.rt[1].fmt = PipeFmt::kB8G8R8A8Unorm;
    std::memcpy(key.rt[1].swizzle, bgra, 4);
    key.rt[1].blend = true;
    key.rt[1].eq_rgb = key.rt[1].eq_a = uint8_t(PipeBlendEq::kAdd);
    key.rt[1].src_rgb = key.rt[1].src_a = key.rt[1].dst_rgb = key.rt[1].dst_a = uint8_t(PipeBlendFactor::kOne);
    // gl_FragColor goes to every colour buffer
    output(varying(4, &slot));
    compile();

    FpSim sim(prog);
    sim.inputs = {{slot, {0.25f, 0.125f, 0.5f, 0.25f}}};
    const float dst[4] = {0.5f, 0.25f, 0.125f, 0.5f};
    for (uint32_t c = 0; c < 4; ++c) sim.dest_rt[5][bgra[c]] = dst[c];
    expect_color(sim, {0.25f, 0.125f, 0.5f, 0.25f}, 2 * fx10_tol);
    const float sum[4] = {0.75f, 0.375f, 0.625f, 0.75f};
    for (uint32_t c = 0; c < 4; ++c) EXPECT_NEAR(sim.out_rt[5][bgra[c]], sum[c], 3 * fx10_tol) << "channel " << c;
}

TEST_F(grate_fp, mrt_discard_stencil) {
    uint32_t cs;
    key.nr_cbufs = 2;
    key.late_stencil = true;
    Def c = varying(4, &cs);
    b.terminate_if(b.flt(Builder::channel(c, 3), b.imm_float(0.5f)));
    output(c, 0);
    output(b.fmul_imm(c, 0.5f), 1);
    compile();

    // all stores and the kill in one batch
    uint32_t last = 0, first = ~0u, n = 0;
    for (uint32_t e = 0; e < prog.num_exec; ++e)
        if (prog.dw[e]) {
            first = std::min(first, e / prog.alu_buffer_size);
            last = std::max(last, e / prog.alu_buffer_size);
            n = e + 1;
        }
    EXPECT_EQ(first, last);
    EXPECT_EQ(prog.pseq_to_dw_exec_nb, n);

    FpSim keep(prog);
    keep.inputs = {{cs, {0.2f, 0.4f, 0.6f, 0.8f}}};
    expect_color(keep, {0.2f, 0.4f, 0.6f, 0.8f}, 2 * fx10_tol);
    EXPECT_EQ(keep.stores, 2u);
    EXPECT_EQ(keep.stencil_stores, 1u);
    EXPECT_NEAR(keep.out_rt[5][3], 0.4f, 2 * fx10_tol);
}

TEST_F(grate_fp, embedded_immediates) {
    uint32_t slot;
    Def c = varying(4, &slot);
    Def x = Builder::channel(c, 0), acc = b.imm_float(0.0f);
    float expected = 0.0f;

    // 40 distinct immediates, more than the 32 constant registers
    for (uint32_t i = 0; i < 40; ++i) {
        const float k = 0.001f * float(i + 3) + 0.0001f;
        acc = b.ffma(x, b.imm_float(k), acc);
        expected += 0.5f * k;
    }
    output(b.vec4(acc, acc, acc, b.imm_float(1.0f)));
    compile();

    ASSERT_TRUE(compiled);
    uint32_t used = 0;
    for (uint32_t i = 0; i < kNumConsts; ++i) used += prog.constant(0, i, 0).type != ConstType::kUnused;
    EXPECT_LT(used, 40u) << "immediates are embedded in ALU3";

    FpSim sim(prog);
    sim.inputs = {{slot, {0.5f, 0, 0, 0}}};
    expect_color(sim, {expected, expected, expected, 1.0f}, 2 * fx10_tol);
}

TEST_F(grate_fp, fx10_constant_pairs) {
    uint32_t slot;
    Def c = varying(4, &slot);
    // a four slot dot product leaves no ALU3 for immediates
    Def d = b.fdot(c, b.imm_vec4(0.25f, 0.75f, 1.5f, -0.125f));
    output(b.vec4(d, d, d, d));
    compile();

    ASSERT_TRUE(compiled);
    uint32_t fx10 = 0;
    for (uint32_t i = 0; i < kNumConsts; ++i) fx10 += prog.constant(0, i, 0).fx10 + prog.constant(0, i, 1).fx10;
    EXPECT_EQ(fx10, 4u) << "exact fx10 values share registers";

    FpSim sim(prog);
    sim.inputs = {{slot, {0.5f, 0.25f, 0.125f, 1.0f}}};
    const float v = 0.5f * 0.25f + 0.25f * 0.75f + 0.125f * 1.5f - 0.125f;
    expect_color(sim, {v, v, v, v}, 2 * fx10_tol);
}

// The original declares the uniform lowp and expects four fx10 halves: krnl IR has no precision, so only the
// values are checked here
TEST_F(grate_fp, lowp_uniform) {
    output(uniform(4, 4));
    compile();

    FpSim sim(prog);
    sim.uniforms = {0, 0, 0, 0, 0.5f, -0.25f, 1.5f, 0.125f};
    expect_color(sim, {0.5f, -0.25f, 1.5f, 0.125f}, fx10_tol);
}

TEST_F(grate_fp, blend_over) {
    uint32_t slot;
    set_blend(PipeFmt::kR8G8B8A8Unorm, {0, 1, 2, 3}, PipeBlendEq::kAdd, PipeBlendFactor::kSrcAlpha, PipeBlendFactor::kOneMinusSrcAlpha);
    output(varying(4, &slot));
    compile();

    const float src[4] = {0.8f, 0.4f, 0.2f, 0.25f}, dst[4] = {0.2f, 0.6f, 1.0f, 0.5f};
    float expected[4];
    for (uint32_t c = 0; c < 4; ++c) expected[c] = src[c] * src[3] + dst[c] * (1.0f - src[3]);

    FpSim sim(prog);
    sim.inputs = {{slot, {src[0], src[1], src[2], src[3]}}};
    set_dest(sim, dst);
    expect_color(sim, {expected[0], expected[1], expected[2], expected[3]}, 3 * fx10_tol);
    EXPECT_EQ(sim.dest_loads, 1u);
    // PSEQ load of render target 1 into r0, r1 or r2, r3 (grate docs)
    bool load = false;
    for (uint32_t w : prog.pseq) load |= w == 0x00810008u || w == 0x0081000au;
    EXPECT_TRUE(load) << "PSEQ destination load word";
}

// glLogicOp on RGBA8: one table lookup per channel on the reserved unit
TEST_F(grate_fp, logicop_table) {
    uint32_t slot;
    set_blend(PipeFmt::kR8G8B8A8Unorm, {0, 1, 2, 3}, PipeBlendEq::kAdd, PipeBlendFactor::kOne, PipeBlendFactor::kZero);
    key.rt[0].blend = false;
    key.logicop = true;
    key.logicop_func = uint8_t(abi::PipeLogicOp::kXor);
    output(varying(4, &slot));
    compile();
    EXPECT_TRUE(prog.samplers_used & (1u << kLogicOpUnit));
    EXPECT_LE(prog.num_exec, 16u);
}

// The table lookups give f(src, dst) of the stored bytes for every source byte (x = src, y = dst)
TEST_F(grate_fp, logicop_table_lookup) {
    uint32_t slot;
    set_blend(PipeFmt::kR8G8B8A8Unorm, {0, 1, 2, 3}, PipeBlendEq::kAdd, PipeBlendFactor::kOne, PipeBlendFactor::kZero);
    key.rt[0].blend = false;
    key.logicop = true;
    key.logicop_func = uint8_t(abi::PipeLogicOp::kXor);
    output(varying(4, &slot));
    compile();
    const std::pair<abi::PipeLogicOp, uint32_t (*)(uint32_t, uint32_t)> ops[] = {
        {abi::PipeLogicOp::kXor, [](uint32_t s, uint32_t d) { return s ^ d; }},
        {abi::PipeLogicOp::kAndReverse, [](uint32_t s, uint32_t d) { return s & ~d; }},
        {abi::PipeLogicOp::kOrInverted, [](uint32_t s, uint32_t d) { return ~s | d; }},
    };
    std::vector<uint8_t> table(256 * 256);
    const float tol = 0.5f / 256 + 1e-6f;
    for (const auto& [op, f] : ops) {
        for (uint32_t y = 0; y < 256; ++y)
            for (uint32_t x = 0; x < 256; ++x) table[y * 256 + x] = uint8_t(f(x, y));
        for (uint32_t s = 0; s < 256; ++s) {
            const uint32_t sb[4] = {s, 255 - s, (s * 7) & 255, (s * 13 + 5) & 255};
            const uint32_t db[4] = {(s * 3) & 255, s, 255 - ((s * 5) & 255), (s * 11 + 1) & 255};
            FpSim sim(prog);
            sim.logic_table = table.data();
            sim.inputs = {{slot, {sb[0] / 255.0f, sb[1] / 255.0f, sb[2] / 255.0f, sb[3] / 255.0f}}};
            const float dst[4] = {db[0] / 255.0f, db[1] / 255.0f, db[2] / 255.0f, db[3] / 255.0f};
            set_dest(sim, dst);
            sim.run();
            ASSERT_TRUE(sim.stored);
            for (uint32_t c = 0; c < 4; ++c)
                EXPECT_NEAR(sim.out[c], (f(sb[c], db[c]) & 255) / 255.0f, tol)
                    << "op " << uint32_t(op) << " channel " << c << " src " << sb[c] << " dst " << db[c];
        }
    }
}

TEST_F(grate_fp, blend_colormask_bgra) {
    uint32_t slot;
    set_blend(PipeFmt::kB8G8R8A8Unorm, {2, 1, 0, 3}, PipeBlendEq::kAdd, PipeBlendFactor::kOne, PipeBlendFactor::kZero, 0x1 | 0x8);
    key.rt[0].blend = false;
    output(varying(4, &slot));
    compile();

    FpSim sim(prog);
    sim.inputs = {{slot, {0.1f, 0.2f, 0.3f, 0.4f}}};
    set_dest(sim, {0.9f, 0.8f, 0.7f, 0.6f});
    expect_color(sim, {0.1f, 0.8f, 0.7f, 0.4f}, 2 * fx10_tol);
}

TEST_F(grate_fp, blend_constant_reverse_subtract) {
    uint32_t slot;
    set_blend(PipeFmt::kR8G8B8A8Unorm, {0, 1, 2, 3}, PipeBlendEq::kReverseSubtract, PipeBlendFactor::kConstColor, PipeBlendFactor::kOne);
    output(varying(4, &slot));
    compile();

    const float src[4] = {0.5f, 0.25f, 1.0f, 0.5f}, dst[4] = {0.75f, 0.5f, 0.5f, 1.0f};
    const float bc[4] = {0.5f, 1.0f, 0.25f, 0.5f};
    float expected[4];
    for (uint32_t c = 0; c < 4; ++c) expected[c] = std::fmax(dst[c] - src[c] * bc[c], 0.0f);

    FpSim sim(prog);
    sim.inputs = {{slot, {src[0], src[1], src[2], src[3]}}};
    std::memcpy(sim.blend_color, bc, sizeof(bc));
    set_dest(sim, dst);
    expect_color(sim, {expected[0], expected[1], expected[2], expected[3]}, 3 * fx10_tol);
}

TEST_F(grate_fp, blend_textured_multiply) {
    uint32_t ts, cs;
    set_blend(PipeFmt::kR8G8B8A8Unorm, {0, 1, 2, 3}, PipeBlendEq::kAdd, PipeBlendFactor::kDstColor, PipeBlendFactor::kSrcColor);
    Def t = texture(0, varying(2, &ts));
    output(b.fmul(t, varying(4, &cs)));
    compile();

    const float st[2] = {0.5f, 0.75f}, col[4] = {0.5f, 1.0f, 0.75f, 1.0f};
    const float dst[4] = {0.25f, 0.5f, 0.75f, 1.0f};
    const float tex[4] = {st[0], st[1], st[0] * st[1], 0.25f};
    float expected[4];
    for (uint32_t c = 0; c < 4; ++c) {
        const float sc = tex[c] * col[c];
        expected[c] = std::fmin(sc * dst[c] + dst[c] * sc, 1.0f);
    }

    FpSim sim(prog);
    sim.inputs = {{ts, {st[0], st[1], 0, 0}}, {cs, {col[0], col[1], col[2], col[3]}}};
    set_dest(sim, dst);
    expect_color(sim, {expected[0], expected[1], expected[2], expected[3]}, 4 * fx10_tol);
}

// all equations with factors of source, destination, constant and SRC_ALPHA_SATURATE (nir_lower_blend)
TEST_F(grate_fp, blend_equations) {
    using BF = PipeBlendFactor;
    uint32_t slot;
    output(varying(4, &slot));
    const float src[4] = {0.75f, 0.25f, 0.5f, 0.375f}, dst[4] = {0.5f, 0.625f, 0.25f, 0.75f};
    const float bc[4] = {0.25f, 0.5f, 0.75f, 0.5f};
    const BF factors[][2] = {
        {BF::kSrcAlpha, BF::kOneMinusSrcAlpha}, {BF::kSrcAlphaSaturate, BF::kOne}, {BF::kOneMinusConstAlpha, BF::kDstAlpha},
        {BF::kDstColor, BF::kSrcColor}, {BF::kConstColor, BF::kOneMinusDstColor},
    };
    auto factor = [&](BF f, uint32_t c) {
        switch (f) {
        case BF::kOne: return 1.0f;
        case BF::kSrcAlpha: return src[3];
        case BF::kOneMinusSrcAlpha: return 1.0f - src[3];
        case BF::kSrcAlphaSaturate: return c < 3 ? std::fmin(src[3], 1.0f - dst[3]) : 1.0f;
        case BF::kOneMinusConstAlpha: return 1.0f - bc[3];
        case BF::kDstAlpha: return dst[3];
        case BF::kDstColor: return dst[c];
        case BF::kSrcColor: return src[c];
        case BF::kConstColor: return bc[c];
        case BF::kOneMinusDstColor: return 1.0f - dst[c];
        default: return 0.0f;
        }
    };
    const PipeBlendEq eqs[] = {PipeBlendEq::kAdd, PipeBlendEq::kSubtract, PipeBlendEq::kReverseSubtract, PipeBlendEq::kMin,
                               PipeBlendEq::kMax};
    for (PipeBlendEq eq : eqs)
        for (const auto& f : factors) {
            set_blend(PipeFmt::kR8G8B8A8Unorm, {0, 1, 2, 3}, eq, f[0], f[1]);
            compile();
            float e[4];
            for (uint32_t c = 0; c < 4; ++c) {
                const float s = src[c] * factor(f[0], c), d = dst[c] * factor(f[1], c);
                float r = eq == PipeBlendEq::kAdd ? s + d : eq == PipeBlendEq::kSubtract ? s - d
                        : eq == PipeBlendEq::kReverseSubtract ? d - s : eq == PipeBlendEq::kMin ? std::fmin(src[c], dst[c])
                                                                                                : std::fmax(src[c], dst[c]);
                e[c] = std::fmin(std::fmax(r, 0.0f), 1.0f);
            }
            FpSim sim(prog);
            sim.inputs = {{slot, {src[0], src[1], src[2], src[3]}}};
            std::memcpy(sim.blend_color, bc, sizeof(bc));
            set_dest(sim, dst);
            const int before = failures;
            // the unorm store saturates the fx10 lanes (UNVERIFIED on hardware)
            sim.run();
            ASSERT_TRUE(sim.stored);
            for (uint32_t c = 0; c < 4; ++c) EXPECT_NEAR(std::fmin(std::fmax(sim.out[c], 0.0f), 1.0f), e[c], 3 * fx10_tol) << "channel " << c;
            if (failures != before) std::printf("  equation %u factors %u %u\n", unsigned(eq), unsigned(f[0]), unsigned(f[1]));
        }
}

bool glsl_fs(const std::string& src, sh::Module& fs, std::string& err);

// sin/cos lowering (nir lowered_sincos) against libm over [-6, 6], the error amplified 32 times past the fx10 store
TEST_F(grate_fp, sincos_accuracy) {
    sh::Module fs;
    std::string err;
    ASSERT_TRUE(glsl_fs("varying vec4 a;\nvoid main() { gl_FragColor = vec4((sin(a.x) - a.y) * 32.0, (cos(a.x) - a.z) * 32.0, 0.0, 1.0)"
                        " + 0.5; }\n", fs, err)) << err;
    Program p;
    const char* why = nullptr;
    ASSERT_TRUE(fb::tegra::fp::compile(fs, key, p, &why, search)) << (why ? why : "?");
    for (int i = 0; i <= 48; ++i) {
        const float x = -6.0f + 0.25f * float(i);
        FpSim sim(p);
        sim.inputs = {{semantic(fs.inputs[0].sem, fs.inputs[0].index), {x, std::sin(x), std::cos(x), 0.0f}}};
        sim.run();
        ASSERT_TRUE(sim.stored);
        EXPECT_NEAR(sim.out[0], 0.5f, 0.06f) << "sin " << x;
        EXPECT_NEAR(sim.out[1], 0.5f, 0.06f) << "cos " << x;
    }
}

// one GLSL shader compiled with the fixture's key, run on one pixel with input 0 = v
struct GlslRun {
    sh::Module fs;
    Program p;
    bool ok = false;
};
bool glsl_compile(GlslRun& r, const char* src, const Key& key) {
    std::string err;
    const bool parsed = glsl_fs(src, r.fs, err);
    EXPECT_TRUE(parsed) << err;
    if (!parsed) return false;
    const char* why = nullptr;
    r.ok = fb::tegra::fp::compile(r.fs, key, r.p, &why);
    EXPECT_TRUE(r.ok) << (why ? why : "?");
    if (r.ok) check_words(r.p);
    return r.ok;
}
uint32_t input_slot(const sh::Module& fs, uint32_t i) { return semantic(fs.inputs[i].sem, fs.inputs[i].index); }
void expect_out(const FpSim& sim, const float (&e)[4], float tol, const char* what) {
    ASSERT_TRUE(sim.stored) << what;
    for (uint32_t c = 0; c < 4; ++c) EXPECT_NEAR(sim.out[c], e[c], tol) << what << " channel " << c;
}

// wraps the sampler can't do (lower_tex_wrap): repeat, mirrored repeat, border inside the unit square
TEST_F(grate_fp, texture_wraps) {
    const char* src = "uniform sampler2D s;\nvarying vec2 t;\nvoid main() { gl_FragColor = texture2D(s, t); }\n";
    key.tex_wrap[0][0] = uint8_t(Wrap::kRepeat), key.tex_wrap[0][1] = uint8_t(Wrap::kMirror);
    GlslRun r;
    ASSERT_TRUE(glsl_compile(r, src, key));
    FpSim sim(r.p);
    sim.inputs = {{input_slot(r.fs, 0), {1.25f, 1.25f, 0, 0}}};
    sim.run();
    expect_out(sim, {0.25f, 0.75f, 0.1875f, 0.25f}, 2 * fx10_tol, "repeat s, mirror t");

    key.tex_wrap[0][0] = key.tex_wrap[0][1] = uint8_t(Wrap::kBorder);
    const float border[4] = {0.125f, 0.375f, 0.625f, 0.875f};
    std::memcpy(key.tex_border[0], border, sizeof(border));
    GlslRun b;
    ASSERT_TRUE(glsl_compile(b, src, key));
    FpSim in(b.p), out(b.p);
    in.inputs = {{input_slot(b.fs, 0), {0.5f, 0.75f, 0, 0}}};
    out.inputs = {{input_slot(b.fs, 0), {0.5f, 1.25f, 0, 0}}};
    in.run(), out.run();
    expect_out(in, {0.5f, 0.75f, 0.375f, 0.25f}, 2 * fx10_tol, "border wrap inside");
    expect_out(out, {border[0], border[1], border[2], border[3]}, 2 * fx10_tol, "border wrap outside");
}

// the sampler LOD bias becomes the lookup's bias: the words of an explicit texture2D bias
TEST_F(grate_fp, texture_lod_bias) {
    key.tex_lod_bias[0] = 1.5f;
    GlslRun k;
    ASSERT_TRUE(glsl_compile(k, "uniform sampler2D s;\nvarying vec2 t;\nvoid main() { gl_FragColor = texture2D(s, t); }\n", key));
    key.tex_lod_bias[0] = 0.0f;
    GlslRun e;
    ASSERT_TRUE(glsl_compile(e, "uniform sampler2D s;\nvarying vec2 t;\nvoid main() { gl_FragColor = texture2D(s, t, 1.5); }\n", key));
    GlslRun n;
    ASSERT_TRUE(glsl_compile(n, "uniform sampler2D s;\nvarying vec2 t;\nvoid main() { gl_FragColor = texture2D(s, t); }\n", key));
    auto same = [](const Program& x, const Program& y) {
        if (x.tex.size() != y.tex.size() || x.mfu.size() != y.mfu.size()) return false;
        for (size_t i = 0; i < x.tex.size(); ++i)
            if (x.tex[i] != y.tex[i]) return false;
        return true;
    };
    EXPECT_TRUE(same(k.p, e.p)) << "key bias as explicit bias";
    EXPECT_FALSE(same(k.p, n.p)) << "bias encoded";
}

// shadow compare in the program (nir_lower_tex_shadow): all functions, reference below, at and above the texel
TEST_F(grate_fp, shadow_compare) {
    const char* src = "#version 120\nuniform sampler2DShadow s;\nvarying vec3 t;\nvoid main() { gl_FragColor = shadow2D(s, t); }\n";
    const float texel = 0.5f, refs[3] = {0.25f, 0.5f, 0.75f};
    for (uint32_t f = 0; f < 8; ++f) {
        key.tex_compare[0] = uint8_t(f);
        GlslRun r;
        ASSERT_TRUE(glsl_compile(r, src, key));
        for (float ref : refs) {
            FpSim sim(r.p);
            sim.inputs = {{input_slot(r.fs, 0), {texel, 0.5f, ref, 0}}};
            sim.run();
            const bool pass = f == 0 ? false : f == 1 ? ref < texel : f == 2 ? ref == texel : f == 3 ? ref <= texel
                            : f == 4 ? ref > texel : f == 5 ? ref != texel : f == 6 ? ref >= texel : true;
            const float v = pass ? 1.0f : 0.0f;
            ASSERT_TRUE(sim.stored);
            EXPECT_NEAR(sim.out[0], v, fx10_tol) << "compare func " << f << " ref " << ref;
            EXPECT_NEAR(sim.out[3], 1.0f, fx10_tol) << "compare func " << f << " alpha";
        }
    }
}

// D16 sampled as LA88: depth = A + (L - A) / 257 (lower_tex_depth)
TEST_F(grate_fp, depth_texture_d16) {
    key.tex_depth = 1;
    GlslRun r;
    ASSERT_TRUE(glsl_compile(r, "uniform sampler2D s;\nvarying vec2 t;\nvoid main() { gl_FragColor = texture2D(s, t); }\n", key));
    FpSim sim(r.p);
    sim.inputs = {{input_slot(r.fs, 0), {0.75f, 0.5f, 0, 0}}};
    sim.run();
    const float a = 0.25f, d = a + (0.75f - a) / 257.0f;
    expect_out(sim, {d, 0.0f, 0.0f, 1.0f}, fx10_tol, "d16");
}

// texture1D as a one texel high 2D lookup (t = s * width), rectangles scaled by the inverse size
TEST_F(grate_fp, texture_1d_rect_size) {
    GlslRun one;
    ASSERT_TRUE(glsl_compile(one, "#version 120\nuniform sampler1D s;\nvarying vec2 t;\nvoid main() { gl_FragColor = texture1D(s, t.x); }\n", key));
    FpSim a(one.p);
    a.tex_size[0][0] = 64.0f, a.tex_size[0][1] = 1.0f;
    a.inputs = {{input_slot(one.fs, 0), {0.0078125f, 0.0f, 0, 0}}};
    a.run();
    expect_out(a, {0.0078125f, 0.5f, 0.00390625f, 0.25f}, fx10_tol, "1d");

    GlslRun rect;
    ASSERT_TRUE(glsl_compile(rect, "#version 120\n#extension GL_ARB_texture_rectangle : enable\nuniform sampler2DRect s;\nvarying vec2 t;\n"
                       "void main() { gl_FragColor = texture2DRect(s, t); }\n", key));
    FpSim b(rect.p);
    b.tex_size[0][0] = 32.0f, b.tex_size[0][1] = 16.0f;
    b.inputs = {{input_slot(rect.fs, 0), {8.0f, 12.0f, 0, 0}}};
    b.run();
    expect_out(b, {0.25f, 0.75f, 0.1875f, 0.25f}, fx10_tol, "rect");

    GlslRun size;
    ASSERT_TRUE(glsl_compile(size, "#version 130\nuniform sampler2D s;\nvoid main() { gl_FragColor = vec4(vec2(textureSize(s, 0)) / 64.0, 0.0, 1.0); }\n",
                 key));
    FpSim c(size.p);
    c.tex_size[0][0] = 32.0f, c.tex_size[0][1] = 16.0f;
    c.run();
    expect_out(c, {0.5f, 0.25f, 0.0f, 1.0f}, fx10_tol, "textureSize");
}

// gl_FragDepth stored as the 20 bit depth's fx10 halves (lower_frag_depth), late depth with the colour
TEST_F(grate_fp, frag_depth_write) {
    GlslRun r;
    ASSERT_TRUE(glsl_compile(r, "#version 120\nvarying vec2 t;\nvoid main() { gl_FragColor = vec4(t, 0.0, 1.0); gl_FragDepth = t.x * 2.0 - 0.5; }\n", key));
    EXPECT_TRUE(r.p.late_depth);
    for (float x : {0.2f, 0.25f, 0.3f, 0.5f, 0.62f, 0.7499f, 0.9f}) {
        FpSim sim(r.p);
        sim.inputs = {{input_slot(r.fs, 0), {x, 0.5f, 0, 0}}};
        sim.run();
        expect_out(sim, {x, 0.5f, 0.0f, 1.0f}, fx10_tol, "colour next to the depth");
        EXPECT_EQ(sim.depth_stores, 1u);
        const float d = std::fmin(std::fmax(x * 2.0f - 0.5f, 0.0f), 1048575.0f / 1048576.0f);
        EXPECT_NEAR(sim.depth_out, d, 2.5e-4f) << "depth of " << x;
    }
}

// two-sided colour: the back colour on back faces, gl_FrontFacing from pface
TEST_F(grate_fp, two_side_color) {
    key.two_side = true;
    output(b.input(Sem::kColor, 0, 4));
    compile();
    for (float face : {1.0f, 0.0f}) {
        FpSim sim(prog);
        sim.face = face;
        sim.inputs = {{semantic(Sem::kColor, 0), {0.25f, 0.5f, 0.75f, 1.0f}}, {semantic(Sem::kBackColor, 0), {1.0f, 0.75f, 0.5f, 0.25f}}};
        sim.run();
        if (face > 0.0f) expect_out(sim, {0.25f, 0.5f, 0.75f, 1.0f}, fx10_tol, "front");
        else expect_out(sim, {1.0f, 0.75f, 0.5f, 0.25f}, fx10_tol, "back");
    }
}

// smooth points: alpha times sat(size / 2 - |pc - 0.5| size), size from dFdx(pc.x) (nir_lower_point_smooth)
TEST_F(grate_fp, point_smooth) {
    key.point_smooth = true;
    uint32_t cs;
    output(varying(4, &cs));
    compile();
    EXPECT_TRUE(prog.discards);
    const float step = 0.125f; // 8 pixel point
    const float base[3][2] = {{0.4375f, 0.4375f}, {0.8125f, 0.4375f}, {0.9375f, 0.4375f}};
    for (const auto& bs : base) {
        std::vector<FpSim> px(4, FpSim(prog));
        float quad[4] = {};
        std::vector<FpSim*> ptrs;
        for (uint32_t l = 0; l < 4; ++l) {
            const float pc[2] = {bs[0] + step * float(l & 1), bs[1] + step * float(l >> 1)};
            px[l].inputs = {{cs, {0.25f, 0.5f, 0.75f, 0.75f}}, {semantic(Sem::kPointCoord, 0), {pc[0], pc[1], 0, 0}}};
            px[l].quad = quad, px[l].quad_pixel = l;
            ptrs.push_back(&px[l]);
        }
        FpSim::run_pixels(ptrs);
        for (uint32_t l = 0; l < 4; ++l) {
            const float dx = bs[0] + step * float(l & 1) - 0.5f, dy = bs[1] + step * float(l >> 1) - 0.5f;
            const float cov = std::fmin(std::fmax(4.0f - std::sqrt(dx * dx + dy * dy) * 8.0f, 0.0f), 1.0f);
            EXPECT_EQ(px[l].killed, cov == 0.0f) << "pixel " << l;
            if (cov == 0.0f || px[l].killed) continue;
            EXPECT_NEAR(px[l].out[3], 0.75f * cov, 3 * fx10_tol) << "pixel " << l << " coverage " << cov;
            EXPECT_NEAR(px[l].out[0], 0.25f, fx10_tol) << "pixel " << l;
        }
    }
}

// smooth lines as quads: alpha times sat(hw - |across|) min(sat(hl - |along|), 2 hl - 1) (nir_lower_aaline_fs)
TEST_F(grate_fp, aaline) {
    key.aaline = 9;
    uint32_t cs;
    output(varying(4, &cs));
    compile();
    EXPECT_FALSE(prog.discards);
    // (across, half width, along, half length): inside, on the side, on an end, outside, a line shorter than a pixel
    const float g[5][4] = {{0.0f, 1.0f, 0.0f, 4.0f}, {0.5f, 1.0f, 1.0f, 4.0f}, {0.25f, 1.5f, 3.75f, 4.0f},
                           {1.25f, 1.0f, 0.0f, 4.0f}, {0.0f, 1.0f, 0.0f, 0.75f}};
    for (const auto& v : g) {
        FpSim sim(prog);
        sim.inputs = {{cs, {0.25f, 0.5f, 0.75f, 0.75f}}, {semantic(Sem::kGeneric, 9), {v[0], v[1], v[2], v[3]}}};
        sim.run();
        const float a = std::fmin(std::fmax(v[1] - std::fabs(v[0]), 0.0f), 1.0f);
        const float l = std::fmin(std::fmin(std::fmax(v[3] - std::fabs(v[2]), 0.0f), 1.0f), 2.0f * v[3] - 1.0f);
        EXPECT_FALSE(sim.killed);
        EXPECT_NEAR(sim.out[3], 0.75f * a * l, 3 * fx10_tol) << "across " << v[0] << " along " << v[2];
        EXPECT_NEAR(sim.out[0], 0.25f, fx10_tol);
    }
}

// The reference side of the cross-checks: interpreter inputs, texel model, kill and fragment coordinates
TEST_F(grate_fp, interpreter_reference) {
    uint32_t ts, cs;
    Def t = varying(2, &ts);
    Def c = varying(4, &cs);
    Def fc = b.input(Sem::kFragCoord, 0, 4);
    b.terminate_if(b.flt(Builder::channel(c, 3), b.imm_float(0.5f)));
    Def m = b.fmul(texture(1, t), c);
    output(b.vec4(Builder::channel(m, 0), Builder::channel(m, 2), b.fmul_imm(Builder::channel(fc, 1), 1.0f / 16),
                  Builder::channel(fc, 3)));
    ASSERT_TRUE(b.finish());
    FpSim keep(prog), kill(prog);
    keep.inputs = {{ts, {0.5f, 0.75f}}, {cs, {1.0f, 0.5f, 0.5f, 1.0f}}, {semantic(Sem::kPosition, 0), {0, 0, 0, 4.0f}}};
    keep.posy = 8192.0f + 2.0f;
    kill.inputs = {{cs, {1.0f, 1.0f, 1.0f, 0.25f}}};
    float out[1][4][4];
    uint32_t alive = 0;
    ASSERT_TRUE(interp_run(b.m, {&keep, &kill, &keep, &kill}, out, 1, alive));
    EXPECT_EQ(alive, 0x5u);
    EXPECT_NEAR(out[0][0][0], 0.5f, 1e-6f);
    EXPECT_NEAR(out[0][0][1], 0.375f * 0.5f, 1e-6f);
    EXPECT_NEAR(out[0][2][2], 2.5f / 16, 1e-6f);
    EXPECT_NEAR(out[0][2][3], 0.25f, 1e-6f);
}

// Known encodings: number formats (grate gfp_emit.c, docs/fragment-shader-isa.md)
TEST_F(grate_fp, number_formats) {
    EXPECT_EQ(fp20_from_float(1.0f), 0x3e000u);
    EXPECT_EQ(fp20_from_float(0.5f), 0x3c000u);
    EXPECT_EQ(fp20_from_float(-2.5f), 0xc0800u);
    EXPECT_EQ(fp20_from_float(0.0f), 0u);
    EXPECT_EQ(fp20_from_float(-0.0f), 0x80000u);
    EXPECT_EQ(fp20_from_float(1.0f + 0x1p-14f), 0x3e000u) << "tie to even, down";
    EXPECT_EQ(fp20_from_float(1.0f + 3 * 0x1p-14f), 0x3e002u) << "tie to even, up";
    EXPECT_EQ(fp20_from_float(std::nanf("")), 0u) << "NaN becomes 0";
    EXPECT_EQ(fp20_from_float(INFINITY), 0x7e000u);
    EXPECT_EQ(fp20_from_float(0x1p40f), 0x7dfffu) << "overflow saturates";
    EXPECT_EQ(fp20_from_float(0x1p-40f), 0u) << "underflow flushes";
    EXPECT_EQ(fp20_to_float(0x3c000), 0.5f);
    EXPECT_EQ(fp20_to_float(0xc0800), -2.5f);
    EXPECT_LE(std::fabs(fp20_to_float(fp20_from_float(0.1f)) - 0.1f), 0.1f * 0x1p-14f);
    EXPECT_EQ(fx10_from_float(1.0f), 0x100u);
    EXPECT_EQ(fx10_from_float(-1.0f), 0x300u);
    EXPECT_EQ(fx10_from_float(0.5f), 0x080u);
    EXPECT_EQ(fx10_from_float(2.0f), 0x1ffu) << "clamps to 511 / 256";
    EXPECT_EQ(fx10_from_float(-3.0f), 0x200u);
    EXPECT_EQ(fx10_from_float(0.5f / 256), 0x001u) << "rounds half away from zero";
    EXPECT_EQ(fx10_from_float(std::nanf("")), 0u);
    EXPECT_EQ(fx10_to_float(0x200), -2.0f);
    EXPECT_EQ(fx10_to_float(0x1ff), 511.0f / 256);
    EXPECT_EQ(color_rt(0), 1u);
    EXPECT_EQ(color_rt(1), 5u);
    EXPECT_EQ(color_rt(7), 11u);
}

// The disassembler names every word of a program
TEST_F(grate_fp, disassembly) {
    uint32_t slot;
    output(texture(0, varying(2, &slot)));
    compile();
    ASSERT_TRUE(compiled);
    gpu::Vec<char> t;
    disassemble(prog, t);
    const std::string s(t.data() ? t.data() : "", t.size());
    EXPECT_TRUE(s.find("tex") != std::string::npos) << s;
    EXPECT_TRUE(s.find("store") != std::string::npos) << s;
}

// Refused shaders say why instead of miscompiling
TEST_F(grate_fp, refuses_unbounded_loop) {
    uint32_t slot;
    Def v = varying(4, &slot);
    const uint32_t r = b.m.temp();
    b.m.emit(Op::kMov, sh::rdst(r), Builder::wide(v));
    b.m.emit(Op::kLoop);
    const uint32_t c = b.m.temp();
    b.m.emit(Op::kSlt, sh::rdst(c, 1), sh::rsrc(r, sh::swz_rep(0)), Builder::wide(b.imm_float(0.0f)));
    b.m.emit(Op::kIf, {}, sh::rsrc(c, sh::swz_rep(0)));
    b.m.emit(Op::kBreak);
    b.m.emit(Op::kEndIf);
    b.m.emit(Op::kAdd, sh::rdst(r), sh::rsrc(r), sh::neg(Builder::wide(b.imm_float(0.25f))));
    b.m.emit(Op::kEndLoop);
    output({sh::rsrc(r), 4});
    ASSERT_TRUE(b.finish());
    const char* err = nullptr;
    ASSERT_TRUE(sh::validate(b.m, &err)) << (err ? err : "?");
    const char* why = nullptr;
    EXPECT_FALSE(fb::tegra::fp::compile(b.m, key, prog, &why, search));
    EXPECT_TRUE(why && *why) << "a reason";
}

// GLSL ES 1.00 shaders, linked with a vertex shader writing their varyings
std::string vs_for(const std::string& fs) {
    std::string vs = "attribute vec4 p;\n", body;
    size_t at = 0;
    while ((at = fs.find("varying", at)) != std::string::npos) {
        const size_t end = fs.find(';', at);
        if (end == std::string::npos) break;
        const std::string decl = fs.substr(at, end - at);
        std::istringstream ts(decl);
        std::vector<std::string> tok;
        for (std::string w; ts >> w;) tok.push_back(w);
        at = end;
        if (tok.size() < 3) continue;
        const std::string& type = tok[tok.size() - 2];
        vs += decl + ";\n";
        body += "    " + tok.back() + " = " + type + "(p.x);\n";
    }
    return vs + "void main() {\n    gl_Position = p;\n" + body + "}\n";
}

bool glsl_fs(const std::string& src, sh::Module& fs, std::string& err) {
    sh::glsl::Options opt;
    // desktop GLSL when the source starts with a #version that is not ES
    opt.es = src.rfind("#version", 0) != 0 || src.find(" es") < src.find('\n');
    if (!opt.es) opt.max_version = 130;
    auto v = std::make_unique<sh::glsl::Shader>(), f = std::make_unique<sh::glsl::Shader>();
    auto p = std::make_unique<sh::glsl::Program>();
    const std::string fsrc = (!opt.es || src.find("precision") != std::string::npos ? "" : "precision mediump float;\n") + src;
    const std::string vsrc = (src.rfind("#version", 0) == 0 ? src.substr(0, src.find('\n') + 1) : "") + vs_for(src);
    if (!sh::glsl::compile(sh::Stage::kVertex, vsrc.data(), vsrc.size(), opt, *v)) return err = std::string("vs: ") + (v->log.data() ? v->log.data() : "?"), false;
    if (!sh::glsl::compile(sh::Stage::kFragment, fsrc.data(), fsrc.size(), opt, *f)) return err = std::string("fs: ") + (f->log.data() ? f->log.data() : "?"), false;
    if (!sh::glsl::link(*v, *f, nullptr, 0, *p)) return err = std::string("link: ") + (p->log.data() ? p->log.data() : "?"), false;
    if (!fs.copy_header(p->fs) || !fs.code.copy_from(p->fs.code)) return err = "out of memory", false;
    if (std::getenv("FP_TEST_DUMP_IR")) {
        std::vector<char> text(1 << 16);
        sh::dump(fs, text.data(), text.size());
        std::fprintf(stderr, "%s\n", text.data());
    }
    return true;
}

struct Rng {
    uint32_t s;
    float next(float lo, float hi) {
        s = s * 1664525u + 1013904223u;
        return lo + (hi - lo) * float(s >> 8) / float(1u << 24);
    }
};

// fs on the model and the interpreter for one quad with random inputs: varyings in [0.05, 0.95], uniforms in
// [0.1, 0.9]; tolerance 6 fx10 steps for the colour store and the fp20 rounding of the steps before it, plus
// 2^-10 of the value
// returns the number of killed pixels
uint32_t glsl_cross(const std::string& name, const sh::Module& fs, const Program& prog, uint32_t seed) {
    Rng rng{seed};
    std::vector<FpSim> px(4, FpSim(prog));
    float quad[4] = {};
    std::vector<float> uni;
    for (const sh::ConstBuf& c : fs.cbufs)
        if (c.binding == 0) uni.resize(c.vec4s * 4);
    for (float& u : uni) u = rng.next(0.1f, 0.9f);
    // u0, u8, u16, u24 are the quad exchange only in programs with derivatives, constants otherwise
    bool derivs = false;
    for (const sh::Inst& in : fs.code) derivs |= in.op == Op::kDdx || in.op == Op::kDdy;
    for (uint32_t l = 0; l < 4; ++l) {
        px[l].uniforms = uni;
        px[l].quad = derivs ? quad : nullptr, px[l].quad_pixel = l;
        px[l].posx = 8192.0f + 3.0f + float(l & 1), px[l].posy = 8192.0f + 7.0f + float(l >> 1);
        px[l].depth = 0.375f + 0.0625f * float(l);
        px[l].face = 1.0f;
    }
    for (const sh::Io& io : fs.inputs) {
        if (io.sem == Sem::kFragCoord || io.sem == Sem::kFrontFace) continue;
        const float base[4] = {rng.next(0.05f, 0.95f), rng.next(0.05f, 0.95f), rng.next(0.05f, 0.95f), rng.next(0.05f, 0.95f)};
        for (uint32_t l = 0; l < 4; ++l) {
            sim::VaryingValue v{semantic(io.sem, io.index), {}};
            // a plane over the quad: derivatives are exact
            for (uint32_t c = 0; c < 4; ++c) v.v[c] = io.interp == sh::Interp::kFlat ? base[c] : base[c] + 0.01f * float(c + 1) * float(l & 1) + 0.02f * float(l >> 1);
            px[l].inputs.push_back(v);
        }
    }
    for (uint32_t l = 0; l < 4; ++l) px[l].inputs.push_back({semantic(Sem::kPosition, 0), {0, 0, 0, 1.5f}});
    std::vector<FpSim*> ptrs;
    std::vector<const FpSim*> cptrs;
    for (FpSim& s : px) ptrs.push_back(&s), cptrs.push_back(&s);
    FpSim::run_pixels(ptrs);
    const uint8_t id[4] = {0, 1, 2, 3};
    cross_check(fs, cptrs, id, 6 * fx10_tol, name.c_str());
    uint32_t killed = 0;
    for (const FpSim& x : px) killed += x.killed;
    return killed;
}

const char* const kCrossShaders[][2] = {
    {"if_else", "varying vec4 a;\nvoid main() { vec4 c = a; if (a.x > 0.5) c = a.yzwx * 0.5; else c.y = 1.0 - a.y; gl_FragColor = c; }\n"},
    {"const_loop", "varying vec4 a;\nvoid main() { vec4 s = vec4(0.0); for (int i = 0; i < 4; i++) s += a * float(i) * 0.1; gl_FragColor = s; }\n"},
    {"builtins", "varying vec4 a;\nvoid main() { gl_FragColor = vec4(smoothstep(0.2, 0.8, a.x), clamp(a.y * 2.0, 0.0, 1.0), mix(a.z, a.w, 0.3), step(0.5, a.w)); }\n"},
    {"tex_discard", "uniform sampler2D s;\nvarying vec4 a;\nvoid main() { vec4 t = texture2D(s, a.xy); if (t.x < 0.5) discard;\n"
                    "  gl_FragColor = vec4(floor(a.z * 3.0) / 3.0, sign(a.w - 0.5) * 0.5 + 0.5, abs(a.x - a.y), t.y); }\n"},
    {"matrix", "uniform mat2 m;\nvarying vec4 a;\nvoid main() { gl_FragColor = vec4(m * a.xy, length(a.zw), dot(a, a) * 0.25); }\n"},
    {"derivs", "#extension GL_OES_standard_derivatives : enable\nprecision mediump float;\nvarying vec4 a;\n"
               "void main() { gl_FragColor = vec4(dFdx(a.x) * 10.0, dFdy(a.y) * 10.0, fwidth(a.z) * 5.0, 1.0); }\n"},
    {"sincos", "varying vec4 a;\nvoid main() { gl_FragColor = vec4(sin(a.x * 3.0), cos(a.y * 3.0), sin(a.z) * 0.5, 1.0) * 0.5 + 0.5; }\n"},
    {"nested_discard", "varying vec4 a;\nvoid main() { vec4 c; if (a.x > 0.5) { if (a.y < 0.5) discard; c = a.yxzw; }\n"
                       "  else { c = a * 0.5; if (a.z > 0.6) discard; } gl_FragColor = c; }\n"},
    {"loop_break", "varying vec4 a;\nvoid main() { vec4 s = vec4(0.0); for (int i = 0; i < 8; i++) { s += a * 0.1; if (s.x > 0.3) break; }\n"
                   "  if (s.y > 0.25) discard; gl_FragColor = s; }\n"},
    {"early_return", "varying vec4 a;\nvoid main() { if (a.x < 0.4) { gl_FragColor = vec4(1.0, 0.0, a.y, 1.0); return; }\n"
                     "  gl_FragColor = a * 0.75; }\n"},
    {"alpha_test_chain", "uniform float mode;\nvarying vec4 a;\nvoid main() { float m = floor(mode * 3.0);\n"
                         "  if (m == 0.0) { if (a.w < 0.3) discard; } else if (m == 1.0) { if (a.w >= 0.6) discard; }\n"
                         "  else if (m == 2.0) { if (a.w < 0.5) discard; } gl_FragColor = a; }\n"},
    {"loop_continue", "varying vec4 a;\nvoid main() { vec4 s = vec4(0.0); for (int i = 0; i < 6; i++) { if (float(i) * 0.15 > a.x) continue;\n"
                      "  s += a * 0.1; if (s.y > 0.2) break; } gl_FragColor = s; }\n"},
    {"loop_return", "varying vec4 a;\nvoid main() { for (int i = 0; i < 4; i++) { if (a.x < float(i) * 0.25) {\n"
                    "  gl_FragColor = vec4(float(i) * 0.25, a.y, 0.0, 1.0); return; } } gl_FragColor = a; }\n"},
    {"divide", "uniform vec4 u;\nvarying vec4 a;\nvoid main() { gl_FragColor = vec4(a.x / (a.y + 0.5), inversesqrt(a.z + 0.25) * 0.5, u.x / u.y * 0.25, exp2(a.w) * 0.4); }\n"},
};

TEST_F(grate_fp, glsl_vs_interpreter) {
    uint32_t seed = 1;
    for (const auto& c : kCrossShaders) {
        sh::Module fs;
        std::string err;
        const bool ok = glsl_fs(c[1], fs, err);
        EXPECT_TRUE(ok) << c[0] << ": " << err;
        if (!ok) continue;
        Program p;
        const char* why = nullptr;
        const bool done = fb::tegra::fp::compile(fs, key, p, &why, search);
        EXPECT_TRUE(done) << c[0] << ": " << (why ? why : "?");
        if (!done) continue;
        check_words(p);
        uint32_t killed = 0;
        for (uint32_t k = 0; k < 8; ++k) killed += glsl_cross(c[0], fs, p, seed++ * 7919u);
        // the random inputs reach both sides of the discards
        if (std::strstr(c[1], "discard")) {
            EXPECT_GT(killed, 0u) << c[0] << ": no pixel killed";
            EXPECT_LT(killed, 32u) << c[0] << ": all pixels killed";
        }
    }
}

// FP_TEST_GLSL=file: the random cross-check of one fragment shader, FP_TEST_DUMP prints its program
TEST_F(grate_fp, glsl_file) {
    const char* path = std::getenv("FP_TEST_GLSL");
    if (!path) return;
    std::ifstream in(path);
    ASSERT_TRUE(in.good()) << path;
    const std::string src((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    sh::Module fs;
    std::string err;
    ASSERT_TRUE(glsl_fs(src, fs, err)) << err;
    Program p;
    const char* why = nullptr;
    ASSERT_TRUE(fb::tegra::fp::compile(fs, key, p, &why, search)) << (why ? why : "?");
    if (std::getenv("FP_TEST_DUMP")) {
        gpu::Vec<char> t;
        disassemble(p, t);
        std::printf("%.*s\n", int(t.size()), t.data());
    }
    for (uint32_t k = 0; k < 8; ++k) glsl_cross(path, fs, p, 1 + k * 7919u);
}

// NVIDIA cgc output: EXEC slots (PSEQ lines) and ALU instructions (ALU lines but nop)
struct Size {
    uint32_t exec = 0, alu = 0;
};

bool nv_size(const std::string& path, Size& s) {
    std::ifstream f(path);
    if (!f) return false;
    for (std::string l; std::getline(f, l);) {
        if (l.rfind("PSEQ:", 0) == 0) s.exec++;
        if (l.rfind("ALU :", 0) == 0) {
            const size_t bar = l.find('|');
            std::string op = bar == std::string::npos ? "" : l.substr(bar + 1);
            op.erase(0, op.find_first_not_of(' '));
            s.alu += op.rfind("nop", 0) != 0;
        }
    }
    return true;
}

Size our_size(const Program& p) {
    const uint64_t nop = uint64_t(0x000fe7e8) << 32 | 0x3e41f200;
    Size s;
    s.exec = p.num_exec;
    for (size_t k = 0; k + 7 < p.alu.size(); k += 8) {
        bool imms = false;
        uint64_t w[4];
        for (uint32_t i = 0; i < 4; ++i) w[i] = uint64_t(p.alu[k + 2 * i]) << 32 | p.alu[k + 2 * i + 1];
        for (uint32_t i = 0; i < 3; ++i)
            for (uint32_t o : {32u, 19u, 6u}) {
                const uint32_t r = (w[i] >> (o + 6)) & 127;
                imms |= r >= 28 && r < 31;
            }
        for (uint32_t i = 0; i < (imms ? 3u : 4u); ++i) s.alu += w[i] != nop;
    }
    return s;
}

const char* oracle_dir = nullptr;

// Plausibility against NVIDIA: the table shows both sizes; only a program over twice NVIDIA's EXEC count plus two
// fails, smaller gaps come from a different scheduler and are explained in the report
TEST_F(grate_fp, oracle_sizes) {
    const char* dir = oracle_dir ? oracle_dir : std::getenv("FP_ORACLE");
    if (!dir) {
        std::printf("oracle_sizes: skipped, no oracle directory (argv[1] or FP_ORACLE)\n");
        return;
    }
    const std::string fsdir = std::string(dir) + "/fs";
    DIR* d = opendir(fsdir.c_str());
    if (!d) {
        std::printf("oracle_sizes: skipped, %s missing\n", fsdir.c_str());
        return;
    }
    std::vector<std::string> names;
    while (dirent* e = readdir(d)) {
        const std::string n = e->d_name;
        if (n.size() > 5 && n.compare(n.size() - 5, 5, ".glsl") == 0) names.push_back(n.substr(0, n.size() - 5));
    }
    closedir(d);
    std::sort(names.begin(), names.end());
    std::printf("%-16s %9s %9s %9s %9s\n", "shader", "EXEC", "NV EXEC", "ALU", "NV ALU");
    uint32_t seed = 101;
    for (const std::string& n : names) {
        std::ifstream f(fsdir + "/" + n + ".glsl");
        std::stringstream src;
        src << f.rdbuf();
        sh::Module fs;
        std::string err;
        const bool ok = glsl_fs(src.str(), fs, err);
        EXPECT_TRUE(ok) << n << ": " << err;
        if (!ok) continue;
        Program p;
        const char* why = nullptr;
        const bool done = fb::tegra::fp::compile(fs, key, p, &why, search);
        EXPECT_TRUE(done) << n << ": " << (why ? why : "?");
        if (!done) continue;
        check_words(p);
        const Size ours = our_size(p);
        Size nv;
        const bool have = nv_size(std::string(dir) + "/out/" + n + ".txt", nv);
        if (have)
            std::printf("%-16s %9u %9u %9u %9u\n", n.c_str(), ours.exec, nv.exec, ours.alu, nv.alu);
        else
            std::printf("%-16s %9u %9s %9u %9s\n", n.c_str(), ours.exec, "-", ours.alu, "-");
        if (have) {
            EXPECT_LE(ours.exec, 2 * nv.exec + 2) << n << ": grossly longer than NVIDIA's program";
        }
        glsl_cross(n, fs, p, seed++);
    }
}

} // namespace

int main(int argc, char** argv) {
    if (argc > 1) oracle_dir = argv[1];
    const char* filter = std::getenv("FP_TEST_FILTER");
    uint32_t run = 0, failed = 0;
    for (const Test& t : tests()) {
        if (filter && !std::strstr(t.name, filter)) continue;
        cur_test = t.name, test_fails = 0;
        t.fn();
        ++run;
        if (test_fails) {
            ++failed;
            std::printf("FAILED %s (%d)\n", t.name, test_fails);
        }
    }
    std::printf("fp_test: %u tests, %u failed, %d checks, %d failures, %llu NOP words\n", run, failed, checks, failures,
                (unsigned long long)nop_words_seen);
    // the encoder pads unused ALU slots with the canonical NOP word
    if (!filter && nop_words_seen == 0) {
        std::printf("FAIL no NOP word 0x000fe7e8_3e41f200 in any program\n");
        return 1;
    }
    return failures ? 1 : 0;
}
