// Host test of the Tegra vertex program compiler: instruction words against NVIDIA cgc and grate, GLSL vertex
// shaders compiled and run in the VP model, compared with the shared IR interpreter
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/nv-common/vp/vp.h"
#include "drivers/nv-common/vp/isa.h"
#include "core/shader/glsl.h"
#include "core/shader/interp.h"
#include "vp_sim.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <random>
#include <string>
#include <vector>

namespace usr {
void* malloc(size_t n) { return std::malloc(n); }
void free(void* p) { std::free(p); }
} // namespace usr

namespace vp = fb::nv::vp;
namespace isa = fb::nv::vp::isa;
namespace S = gpu::shader;
namespace ip = gpu::shader::interp;
using vpsim::f;
using vpsim::u;

namespace {

int failures = 0, checks = 0, test_fails = 0, cases = 0;
std::string cur_test;
bool verbose = false;
const char* only = nullptr; // -t: cases whose name contains this
uint32_t seed = 1;
const vp::Target* tgt = &vp::kTegra;
const vpsim::Config* scfg = &vpsim::kTegra;
bool tegra() { return tgt == &vp::kTegra; }

#define EXPECT(c, ...)                                                                                                 \
    do {                                                                                                               \
        ++checks;                                                                                                      \
        if (!(c)) {                                                                                                    \
            ++failures;                                                                                                \
            if (++test_fails <= 4) {                                                                                   \
                std::printf("FAIL %s:%d [%s]: %s: ", __FILE__, __LINE__, cur_test.c_str(), #c);                        \
                std::printf(__VA_ARGS__);                                                                              \
                std::printf("\n");                                                                                     \
            }                                                                                                          \
        }                                                                                                              \
    } while (0)

bool skip(const std::string& name) { return only && name.find(only) == std::string::npos; }

void begin(const std::string& name) {
    cur_test = name;
    test_fails = 0;
    ++cases;
}

void dump(const vp::Program& p) {
    for (uint32_t i = 0; i < p.insns(); ++i) std::printf("  %3u: %s\n", i, vpsim::disasm(&p.words[i * 4], *scfg).c_str());
    for (uint32_t s = 0; s < p.consts.size(); ++s) {
        const vp::Const& c = p.consts[s];
        if (c.kind == vp::ConstKind::kUniform) std::printf("  c%u = cbuf%u[%u] int %x\n", s, c.buf, c.index, c.to_float);
        else if (c.kind == vp::ConstKind::kInstanceId) std::printf("  c%u = instance id\n", s);
        else std::printf("  c%u = %g %g %g %g\n", s, f(c.value[0]), f(c.value[1]), f(c.value[2]), f(c.value[3]));
    }
}

// ---- Instruction words

bool words_equal(const isa::Insn& in, const uint32_t (&want)[4]) {
    uint32_t w[4];
    isa::encode(in, vp::kTegra.branch_bits, w);
    const bool ok = !std::memcmp(w, want, sizeof(w));
    if (!ok)
        std::printf("  got %08x %08x %08x %08x, want %08x %08x %08x %08x\n", w[0], w[1], w[2], w[3], want[0], want[1],
                    want[2], want[3]);
    return ok;
}

isa::Src temp(uint8_t r, uint8_t swz = isa::kSwzId) { return {isa::kTemp, r, swz, false, false}; }
isa::Src cnst(uint8_t swz = isa::kSwzId) { return {isa::kConst, 0, swz, false, false}; }
isa::Src attr(uint8_t swz = isa::kSwzId) { return {isa::kAttr, 0, swz, false, false}; }
isa::Src undef() { return {isa::kUndef, 0, isa::kSwzId, false, false}; }

void test_words() {
    begin("cgc words");
    // NVIDIA cgc --vertex output (Ouya, ~/src/arm/tmp/piglit/cgc-vs.txt): mov o0, v0 with and without the end bit
    isa::Insn mov;
    mov.vop = isa::kVMov, mov.vmask = 0xf, mov.exp = 0, mov.exp_vec = true;
    EXPECT(words_equal(mov, {0x401f9c6c, 0x0040000d, 0x8106c083, 0x6041ff80}), "mov o0.xyzw, v0.xyzw");
    mov.end = true;
    EXPECT(words_equal(mov, {0x401f9c6c, 0x0040000d, 0x8106c083, 0x6041ff81}), "mov o0.xyzw, v0.xyzw end");
    isa::Insn psz;
    psz.vop = isa::kVMov, psz.vmask = 0x1, psz.exp = 6, psz.exp_vec = true, psz.attr = 1;
    psz.s[0].swz = 0, psz.end = true;
    EXPECT(words_equal(psz, {0x401f9c6c, 0x00400100, 0x0106c083, 0x60411f99}), "mov o6.x, v1.xxxx");
    isa::Insn col = mov;
    col.end = false, col.attr = 2, col.exp = 7;
    EXPECT(words_equal(col, {0x401f9c6c, 0x0040020d, 0x8106c083, 0x6041ff9c}), "mov o7.xyzw, v2.xyzw");

    // grate's hardware-tested programs (grate tests/grate/asm/vs_*.txt), assembled by grate's vertex_asm.y: its
    // defaults are condition 0 instead of cgc's TR and undefined (type 0) unused sources
    begin("grate words");
    auto g = [](isa::Insn in) {
        in.cond = 0;
        for (isa::Src& s : in.s)
            if (s.type == isa::kAttr && !s.reg && s.swz == isa::kSwzId) s = undef();
        return in;
    };
    { // ARLv A0.x***, c[95].yyyy
        isa::Insn in;
        in.vop = isa::kVArl, in.vdst = 0, in.vmask = 1, in.cidx = 95, in.s[0] = cnst(0x55);
        EXPECT(words_equal(g(in), {0x0000006c, 0x0345f02a, 0x8186c003, 0x60011ffc}), "arl");
    }
    { // ARRv A0.***w, c[95].zzzz
        isa::Insn in;
        in.vop = isa::kVArr, in.vdst = 0, in.vmask = 8, in.cidx = 95, in.s[0] = cnst(0xaa);
        EXPECT(words_equal(g(in), {0x0000006c, 0x05c5f055, 0x0186c003, 0x60003ffc}), "arr");
    }
    { // EXEC(export[7]=vector) MOVv r63.xy**, a[A0.x].xyzw
        isa::Insn in;
        in.vop = isa::kVMov, in.vmask = 3, in.exp = 7, in.exp_vec = true, in.attr_rel = true;
        in = g(in);
        in.s[0] = attr();
        EXPECT(words_equal(in, {0x481f806c, 0x0040000d, 0x8106c003, 0x60019f9c}), "relative attribute");
    }
    { // EXEC(export[7]=vector) MOVv r63.**zw, c[A0.w + 155].xyzw
        isa::Insn in;
        in.vop = isa::kVMov, in.vmask = 0xc, in.exp = 7, in.exp_vec = true, in.const_rel = true, in.addr = 3;
        in.cidx = 155, in.s[0] = cnst();
        EXPECT(words_equal(g(in), {0x401f806f, 0x0049b00d, 0x8186c003, 0x60007f9e}), "relative constant");
    }
    { // EXEC(export[A0.y]=vector) MOVv r63.x***, c[A0.y + 126].zzzz
        isa::Insn in;
        in.vop = isa::kVMov, in.vmask = 1, in.exp = 0, in.exp_vec = true, in.exp_rel = true, in.const_rel = true;
        in.addr = 1, in.cidx = 126, in.s[0] = cnst(0xaa);
        EXPECT(words_equal(g(in), {0x501f806d, 0x0047e055, 0x0186c003, 0x60011f82}), "relative export");
    }
    { // EXEC(eq) BRAs 3
        isa::Insn in;
        in.sop = isa::kSBra, in.target = 3, in.vdst = 63;
        in = g(in);
        in.cond = isa::kEq, in.vdst = 0; // grate leaves rD 0 with NOPv omitted
        EXPECT(words_equal(in, {0x0000086c, 0x4800000d, 0x8006c000, 0x60001ffc}), "bra");
    }
    { // EXEC(export[0]=vector)(eq) MOVv r63.xyzw, a[0].xyzw; BRAs 7
        isa::Insn in;
        in.vop = isa::kVMov, in.vmask = 0xf, in.exp = 0, in.exp_vec = true, in.sop = isa::kSBra, in.target = 7;
        in = g(in);
        in.cond = isa::kEq, in.s[0] = attr();
        EXPECT(words_equal(in, {0x401f886c, 0x4840000d, 0x8106c000, 0xe001ff80}), "mov and bra");
    }
    { // EXEC(eq) ARLv A0.xy**, c[77].xyzw; CALs 2
        isa::Insn in;
        in.vop = isa::kVArl, in.vdst = 0, in.vmask = 3, in.cidx = 77, in.s[0] = cnst(), in.sop = isa::kSCal, in.target = 2;
        in = g(in);
        in.cond = isa::kEq;
        EXPECT(words_equal(in, {0x0000086c, 0x5b44d00d, 0x8186c000, 0x40019ffc}), "arl and cal");
    }
    { // EXEC(export[7]=vector)(eq) MOVv r63.xyzw, a[A0.y + 5].xyzw; RETs
        isa::Insn in;
        in.vop = isa::kVMov, in.vmask = 0xf, in.exp = 7, in.exp_vec = true, in.attr_rel = true, in.addr = 1, in.attr = 5;
        in.sop = isa::kSRet;
        in = g(in);
        in.cond = isa::kEq, in.s[0] = attr();
        EXPECT(words_equal(in, {0x481f886d, 0x6040050d, 0x8106c003, 0x6001ff9c}), "mov and ret");
    }
    { // EXEC(export[0]=vector) MOVv r63.xyzw, a[0].xyzw; MOVs r0.xyzw, c[1].xyzw
        isa::Insn in;
        in.vop = isa::kVMov, in.vmask = 0xf, in.exp = 0, in.exp_vec = true;
        in.sop = isa::kSMov, in.sdst = 0, in.smask = 0xf, in.cidx = 1, in.s[2] = cnst();
        in = g(in);
        in.s[0] = attr();
        EXPECT(words_equal(in, {0x401f806c, 0x0840100d, 0x8106c003, 0x607fe000}), "vector and scalar mov");
    }
    { // EXEC(export[31]=vector)(cs)(cwr)(cr=1) SEQv r63.xyzw, r0.xyzw, c[2].xyzw
        isa::Insn in;
        in.vop = isa::kVSeq, in.vmask = 0xf, in.exp_vec = true, in.cc_set = true, in.cc_reg = 1, in.cidx = 2, in.sdst = 0;
        in.s[0] = temp(0), in.s[1] = cnst();
        EXPECT(words_equal(g(in), {0x621fc06c, 0x0400200d, 0x8086c0c3, 0x6001e07c}), "condition set");
    }
    { // EXEC(export[7]=vector)(cc)(cr=1)(gt)(p.xyzw) MOVv r63.xyzw, c[2].zzzz
        isa::Insn in;
        in.vop = isa::kVMov, in.vmask = 0xf, in.exp = 7, in.exp_vec = true, in.pred = true, in.cc_reg = 1, in.cidx = 2, in.sdst = 0;
        in.s[0] = cnst(0xaa);
        in = g(in);
        in.cond = isa::kGt;
        EXPECT(words_equal(in, {0x421fb06c, 0x00402055, 0x0186c003, 0x6001e01c}), "predicated write");
    }
}

// ---- GLSL to IR

S::glsl::Options glsl_options() {
    S::glsl::Options o;
    o.max_version = 130;
    o.instancing = true;
    return o;
}

// Fragment shader that reads every varying the vertex shader declares, so the linker keeps them
std::string reader_fs(const std::string& vs, int version) {
    std::string decl, sum = "vec4 s = vec4(0.0);\n";
    const char* kw = version >= 130 ? "out " : "varying ";
    size_t pos = 0;
    while ((pos = vs.find(kw, pos)) != std::string::npos) {
        if (pos && vs[pos - 1] != '\n' && vs[pos - 1] != ' ') {
            ++pos;
            continue;
        }
        const size_t e = vs.find(';', pos);
        std::string d = vs.substr(pos + std::strlen(kw), e - pos - std::strlen(kw));
        const size_t sp = d.find(' ');
        const std::string type = d.substr(0, sp), name = d.substr(sp + 1);
        decl += std::string(version >= 130 ? "in " : "varying ") + type + " " + name + ";\n";
        if (type == "float") sum += "s += vec4(" + name + ");\n";
        else if (type == "vec2") sum += "s += vec4(" + name + ", 0.0, 0.0);\n";
        else if (type == "vec3") sum += "s += vec4(" + name + ", 0.0);\n";
        else sum += "s += " + name + ";\n";
        pos = e;
    }
    if (vs.find("gl_FrontColor") != std::string::npos) sum += "s += gl_Color;\n";
    if (vs.find("gl_FrontSecondaryColor") != std::string::npos) sum += "s += gl_SecondaryColor;\n";
    if (vs.find("gl_FogFragCoord") != std::string::npos) sum += "s += vec4(gl_FogFragCoord);\n";
    for (int t = 0; t < 4; ++t)
        if (vs.find("gl_TexCoord[" + std::to_string(t) + "]") != std::string::npos)
            sum += "s += gl_TexCoord[" + std::to_string(t) + "];\n";
    std::string head = version >= 130 ? "#version 130\n" : "#version 120\n";
    return head + decl + "void main() {\n" + sum + "gl_FragColor = s;\n}\n";
}

struct Built {
    std::unique_ptr<S::glsl::Program> prog = std::make_unique<S::glsl::Program>();
    vp::Program vp;
    bool ok = false;
    const char* why = nullptr;
    std::string err;
};

int version_of(const std::string& vs) { return vs.find("#version 130") != std::string::npos ? 130 : 120; }

uint8_t g_clip_keep = 0x3f; // the clip distances in hardware slots
bool build(const std::string& vs, Built& b) {
    const S::glsl::Options opt = glsl_options();
    auto v = std::make_unique<S::glsl::Shader>(), fr = std::make_unique<S::glsl::Shader>();
    const std::string fs = reader_fs(vs, version_of(vs));
    if (!S::glsl::compile(S::Stage::kVertex, vs.data(), vs.size(), opt, *v))
        return b.err = std::string("vs: ") + (v->log.data() ? v->log.data() : "?"), false;
    if (!S::glsl::compile(S::Stage::kFragment, fs.data(), fs.size(), opt, *fr))
        return b.err = std::string("fs: ") + (fr->log.data() ? fr->log.data() : "?") + "\n" + fs, false;
    if (!S::glsl::link(*v, *fr, nullptr, 0, *b.prog))
        return b.err = std::string("link: ") + (b.prog->log.data() ? b.prog->log.data() : "?"), false;
    b.ok = vp::compile(b.prog->vs, *tgt, b.vp, &b.why, g_clip_keep);
    return true;
}

// ---- Running both sides

struct Env {
    std::vector<uint32_t> cbuf; // binding 0
    uint32_t instance = 0;
};
struct Vtx {
    float a[16][4] = {};
    int32_t ia[16][4] = {}; // integer attributes
};

bool is_int(S::glsl::GlType t) {
    using T = S::glsl::GlType;
    return t == T::kInt || t == T::kIVec2 || t == T::kIVec3 || t == T::kIVec4 || t == T::kUint || t == T::kUVec2 ||
           t == T::kUVec3 || t == T::kUVec4;
}
bool is_bool(S::glsl::GlType t) {
    using T = S::glsl::GlType;
    return t == T::kBool || t == T::kBVec2 || t == T::kBVec3 || t == T::kBVec4;
}

// Random uniform values by type: floats in [-2, 2], integers in [-4, 4], booleans 0 / 1
void fill_uniforms(const S::glsl::Program& p, Env& e, std::mt19937& rng) {
    e.cbuf.assign(size_t(p.uniform_vec4s[S::glsl::kLinkVertex]) * 4, 0);
    std::uniform_real_distribution<float> fd(-2.0f, 2.0f);
    for (const S::glsl::Uniform& un : p.uniforms) {
        const uint32_t off = un.offset[S::glsl::kLinkVertex];
        if (off == S::glsl::kNoSlot || un.sampler != S::glsl::kNoSlot) continue;
        for (uint32_t k = 0; k < un.array; ++k)
            for (uint32_t c = 0; c < un.cols; ++c)
                for (uint32_t r = 0; r < un.rows; ++r) {
                    const uint32_t w = off + (k * un.cols + c) * un.col_slots() * 4 + r;
                    if (w >= e.cbuf.size()) continue;
                    if (is_int(un.type)) e.cbuf[w] = uint32_t(int32_t(rng() % 9) - 4);
                    else if (is_bool(un.type)) e.cbuf[w] = rng() & 1;
                    else e.cbuf[w] = u(fd(rng));
                }
    }
}

// Sets the words of uniform `name` (element 0 on) to the values
void set_uniform(const S::glsl::Program& p, Env& e, const char* name, const std::vector<float>& v, bool ints = false) {
    uint32_t un = 0, el = 0;
    if (!S::glsl::find_uniform(p, name, std::strlen(name), un, el)) return;
    const S::glsl::Uniform& x = p.uniforms[un];
    const uint32_t off = x.offset[S::glsl::kLinkVertex];
    if (off == S::glsl::kNoSlot) return;
    uint32_t i = 0;
    for (uint32_t k = el; k < x.array && i < v.size(); ++k)
        for (uint32_t c = 0; c < x.cols && i < v.size(); ++c)
            for (uint32_t r = 0; r < x.rows && i < v.size(); ++r, ++i) {
                const uint32_t w = off + (k * x.cols + c) * x.col_slots() * 4 + r;
                if (w < e.cbuf.size()) e.cbuf[w] = ints ? uint32_t(int32_t(v[i])) : u(v[i]);
            }
}

struct Outputs {
    float v[S::kMaxIo][4];
};

// IR interpreter for up to 16 vertices
bool run_ir(const S::Module& m, const Env& e, const std::vector<Vtx>& vs, std::vector<Outputs>& out) {
    ip::Program* prog = ip::create(m);
    if (!prog) return false;
    auto mach = std::make_unique<ip::Machine>();
    mach->bind(prog);
    mach->set_cbuf(0, reinterpret_cast<const uint8_t*>(e.cbuf.data()), e.cbuf.size() * 4);
    out.assign(vs.size(), Outputs{});
    for (size_t base = 0; base < vs.size(); base += ip::kRunLanes) {
        const uint32_t n = uint32_t(std::min<size_t>(ip::kRunLanes, vs.size() - base));
        for (uint32_t l = 0; l < n; ++l) {
            const Vtx& v = vs[base + l];
            for (uint32_t i = 0; i < m.inputs.size(); ++i) {
                ip::Reg* r = mach->in(i, 0, l / ip::kLanes);
                for (uint32_t c = 0; c < 4; ++c) {
                    const S::Io& io = m.inputs[i];
                    uint32_t bits = 0;
                    if (io.sem == S::Sem::kInstanceId) bits = c ? 0 : e.instance;
                    else if (io.sem == S::Sem::kGeneric) bits = u(v.a[io.index][c]);
                    r->v[c][l % ip::kLanes] = bits;
                }
            }
        }
        const uint32_t done = mach->run(n == ip::kRunLanes ? 0xffff : (1u << n) - 1, false);
        if (done != (n == ip::kRunLanes ? 0xffffu : (1u << n) - 1)) return false;
        for (uint32_t l = 0; l < n; ++l)
            for (uint32_t o = 0; o < m.outputs.size(); ++o)
                for (uint32_t c = 0; c < 4; ++c) out[base + l].v[o][c] = f(mach->out(o, l / ip::kLanes)->v[c][l % ip::kLanes]);
    }
    ip::destroy(prog);
    return true;
}

void sim_setup(const vp::Program& p, const Env& e, const Vtx& v, vpsim::Machine& s) {
    s.cfg = *scfg;
    s.words.assign(p.words.begin(), p.words.end());
    for (const vp::Const& c : p.consts)
        for (uint32_t k = 0; k < 4; ++k) {
            uint32_t bits = 0;
            if (c.kind == vp::ConstKind::kImmediate) bits = c.value[k];
            else if (c.kind == vp::ConstKind::kInstanceId) bits = k ? 0 : u(float(e.instance));
            else {
                const size_t w = size_t(c.index) * 4 + k;
                bits = c.buf == 0 && w < e.cbuf.size() ? e.cbuf[w] : 0;
                if (c.to_float >> k & 1) bits = u(float(int32_t(bits)));
            }
            s.consts.push_back(f(bits));
        }
    for (uint32_t a = 0; a < 16; ++a)
        for (uint32_t c = 0; c < 4; ++c) s.attr[a][c] = (p.int_attribs >> a & 1) ? float(v.ia[a][c]) : v.a[a][c];
    for (auto& x : s.exports)
        for (float& y : x) y = NAN;
}

// Export register of an output; one the program writes first (unused NV4x registers keep the default)
int export_of(const vp::Program& p, S::Sem sem, uint8_t index = 0) {
    int first = -1;
    for (uint32_t x = 0; x < p.exports.size(); ++x)
        if (p.exports[x].sem == sem && p.exports[x].index == index) {
            if (p.exports[x].mask) return int(x);
            if (first < 0) first = int(x);
        }
    return first;
}

// Result of component c of output (sem, index), false where the program does not write it
bool out_comp(const vp::Program& p, const vpsim::Machine& s, S::Sem sem, uint8_t index, uint32_t c, float& v) {
    int x = -1;
    uint32_t k = c;
    if (sem == S::Sem::kClipDist && tgt->outputs != vp::Outputs::kList) {
        const uint32_t src = 4u * index + c; // its hardware slot: packed in clip_keep
        if (!(p.clip_keep >> src & 1)) return false;
        const uint32_t d = static_cast<uint32_t>(__builtin_popcount(p.clip_keep & ((1u << src) - 1)));
        for (uint32_t r = 0; r < p.exports.size() && x < 0; ++r) {
            const vp::Export& e = p.exports[r];
            if (e.clip != 0xff && d >= e.clip && d < uint32_t(e.clip + e.clip_n)) x = int(r), k = d - e.clip + e.clip_comp;
        }
    } else {
        x = export_of(p, sem, index);
        if (x >= 0 && p.exports[x].clip != 0xff && k) return false; // .yzw: clip distances
    }
    if (x < 0 || !(p.exports[x].mask >> k & 1)) return false;
    v = s.exports[x][k];
    return true;
}

bool close(float a, float b, float rel, float abs_tol) {
    if (std::isnan(a) || std::isnan(b)) return std::isnan(a) && std::isnan(b);
    if (std::isinf(a) || std::isinf(b)) return a == b;
    return std::fabs(a - b) <= abs_tol + rel * std::max(std::fabs(a), std::fabs(b));
}

struct Case {
    std::string name, vs;
    std::function<void(const S::glsl::Program&, Env&, std::mt19937&)> uniforms; // after the random fill
    std::function<void(Vtx&, std::mt19937&)> attribs;                            // after the random fill
    float rel = 2e-5f, abs_tol = 2e-5f;
    uint32_t vertices = 48, instances = 1;
};

// Compiles the case, runs it on both sides and compares every export the program writes
bool diff(const Case& cs, Built* keep = nullptr) {
    if (skip(cs.name)) return true;
    begin(cs.name);
    Built local;
    Built& b = keep ? *keep : local;
    if (!build(cs.vs, b)) {
        EXPECT(false, "%s", b.err.c_str());
        return false;
    }
    if (verbose) {
        std::vector<char> text(1 << 20);
        S::dump(b.prog->vs, text.data(), text.size());
        std::printf("%s\n", text.data());
    }
    EXPECT(b.ok, "refused: %s", b.why ? b.why : "?");
    if (!b.ok) return false;
    const S::Module& m = b.prog->vs;
    if (verbose) {
        std::printf("%s: %u instructions, %zu constants\n", cs.name.c_str(), b.vp.insns(), b.vp.consts.size());
        dump(b.vp);
    }
    std::mt19937 rng(seed * 7919u + uint32_t(std::hash<std::string>{}(cs.name)));
    std::uniform_real_distribution<float> fd(-2.0f, 2.0f);
    for (uint32_t inst = 0; inst < cs.instances; ++inst) {
        Env e;
        fill_uniforms(*b.prog, e, rng);
        e.instance = inst * 3 + 1;
        if (cs.uniforms) cs.uniforms(*b.prog, e, rng);
        std::vector<Vtx> vs(cs.vertices);
        for (Vtx& v : vs) {
            for (auto& a : v.a)
                for (float& x : a) x = fd(rng);
            if (cs.attribs) cs.attribs(v, rng);
        }
        std::vector<Outputs> ref;
        if (!run_ir(m, e, vs, ref)) {
            EXPECT(false, "interpreter failed");
            return false;
        }
        for (size_t vi = 0; vi < vs.size(); ++vi) {
            vpsim::Machine s;
            sim_setup(b.vp, e, vs[vi], s);
            const bool ok = s.run();
            EXPECT(ok, "vertex %zu: %s", vi, s.err.c_str());
            if (!ok) {
                if (test_fails <= 1) dump(b.vp);
                return false;
            }
            for (uint32_t o = 0; o < m.outputs.size(); ++o)
                for (uint32_t c = 0; c < 4; ++c) {
                    float got = 0;
                    if (!out_comp(b.vp, s, m.outputs[o].sem, m.outputs[o].index, c, got)) continue;
                    const float want = ref[vi].v[o][c];
                    EXPECT(close(got, want, cs.rel, cs.abs_tol), "vertex %zu output %u.%c: %.9g, interpreter %.9g", vi, o,
                           "xyzw"[c], got, want);
                    if (!close(got, want, cs.rel, cs.abs_tol) && test_fails == 1 && !verbose) dump(b.vp);
                }
        }
    }
    return true;
}

// Compiles and expects a refusal containing `reason`
void refuse(const std::string& name, const std::string& vs, const char* reason) {
    begin(name);
    Built b;
    if (!build(vs, b)) {
        EXPECT(false, "%s", b.err.c_str());
        return;
    }
    EXPECT(!b.ok && b.why && std::strstr(b.why, reason), "compiled (%u instructions) or other reason: %s", b.vp.insns(),
           b.why ? b.why : "none");
}


bool built(const std::string& vs, Built& b) {
    const bool ok = build(vs, b) && b.ok;
    EXPECT(ok, "%s%s", b.err.c_str(), b.why ? b.why : "");
    return ok;
}

// Runs program b once with the given uniforms and attributes (by name) and returns the exports
struct Fixed {
    std::vector<std::pair<std::string, std::vector<float>>> uniforms, attribs;
    uint32_t instance = 0;
};
bool run_fixed(Built& b, const Fixed& fx, vpsim::Machine& s) {
    Env e;
    e.cbuf.assign(size_t(b.prog->uniform_vec4s[S::glsl::kLinkVertex]) * 4, 0);
    e.instance = fx.instance;
    for (const auto& un : fx.uniforms) {
        uint32_t x = 0, el = 0;
        const bool ints = S::glsl::find_uniform(*b.prog, un.first.c_str(), un.first.size(), x, el) &&
                          (is_int(b.prog->uniforms[x].type) || is_bool(b.prog->uniforms[x].type));
        set_uniform(*b.prog, e, un.first.c_str(), un.second, ints);
    }
    Vtx v;
    for (const auto& at : fx.attribs)
        for (const S::glsl::Attribute& a : b.prog->attribs)
            if (at.first == b.prog->str(a.name))
                for (uint32_t c = 0; c < 4 && c < at.second.size(); ++c) {
                    v.a[a.location][c] = at.second[c];
                    v.ia[a.location][c] = int32_t(at.second[c]);
                }
    sim_setup(b.vp, e, v, s);
    const bool ok = s.run();
    EXPECT(ok, "%s", s.err.c_str());
    if (verbose) {
        std::vector<char> text(1 << 20);
        S::dump(b.prog->vs, text.data(), text.size());
        std::printf("%s\n", text.data());
        dump(b.vp);
        for (uint32_t x = 0; x < b.vp.exports.size(); ++x)
            std::printf("  export %u sem %u.%u mask %x: %g %g %g %g\n", x, unsigned(b.vp.exports[x].sem), b.vp.exports[x].index,
                        b.vp.exports[x].mask, s.exports[x][0], s.exports[x][1], s.exports[x][2], s.exports[x][3]);
    }
    return ok;
}

// Export register of the IR output with this semantic, or -1

void expect_vec(const vpsim::Machine& s, int x, std::initializer_list<float> want, uint8_t mask = 0xf, float tol = 1e-5f) {
    const int n = int(sizeof(s.exports) / sizeof(s.exports[0]));
    EXPECT(x >= 0 && x < n, "no export");
    if (x < 0 || x >= n) return;
    uint32_t c = 0;
    for (float w : want) {
        if (mask >> c & 1)
            EXPECT(close(s.exports[x][c], w, tol, tol), "export %d.%c: %.9g, want %.9g", x, "xyzw"[c], s.exports[x][c], w);
        ++c;
    }
}

// Hand-built IR, for the cases the GLSL frontend does not produce: random constant buffer 0 and attributes
void diff_ir(const std::string& name, const S::Module& m, std::function<void(Env&, std::vector<Vtx>&, std::mt19937&)> setup = nullptr) {
    if (skip(name)) return;
    begin(name);
    vp::Program p;
    const char* why = nullptr;
    const bool ok = vp::compile(m, *tgt, p, &why);
    EXPECT(ok, "refused: %s", why ? why : "?");
    if (!ok) return;
    if (verbose) {
        std::vector<char> text(1 << 20);
        S::dump(m, text.data(), text.size());
        std::printf("%s\n%s: %u instructions\n", text.data(), name.c_str(), p.insns());
        dump(p);
    }
    std::mt19937 rng(seed * 104729u + uint32_t(std::hash<std::string>{}(name)));
    std::uniform_real_distribution<float> fd(-2.0f, 2.0f);
    for (uint32_t round = 0; round < 4; ++round) {
        Env e;
        e.instance = round * 5;
        for (const S::ConstBuf& cb : m.cbufs)
            if (cb.binding == 0) e.cbuf.resize(size_t(cb.vec4s) * 4);
        for (uint32_t& w : e.cbuf) w = u(fd(rng));
        std::vector<Vtx> vs(32);
        for (Vtx& v : vs)
            for (auto& a : v.a)
                for (float& x : a) x = fd(rng);
        if (setup) setup(e, vs, rng);
        std::vector<Outputs> ref;
        if (!run_ir(m, e, vs, ref)) {
            EXPECT(false, "interpreter failed");
            return;
        }
        for (size_t vi = 0; vi < vs.size(); ++vi) {
            vpsim::Machine sm;
            sim_setup(p, e, vs[vi], sm);
            const bool run = sm.run();
            EXPECT(run, "vertex %zu: %s", vi, sm.err.c_str());
            if (!run) return;
            for (uint32_t o = 0; o < m.outputs.size(); ++o)
                for (uint32_t c = 0; c < 4; ++c) {
                    float got = 0;
                    if (!out_comp(p, sm, m.outputs[o].sem, m.outputs[o].index, c, got)) continue;
                    const float want = ref[vi].v[o][c];
                    EXPECT(close(got, want, 2e-5f, 2e-5f), "vertex %zu output %u.%c: %.9g, interpreter %.9g", vi, o, "xyzw"[c],
                           got, want);
                    if (!close(got, want, 2e-5f, 2e-5f) && test_fails == 1) dump(p);
                }
        }
    }
}

S::Dst dreg(uint32_t r, uint8_t mask = S::kMaskAll) { return {S::File::kTemp, mask, false, 0, r, S::kNoRel}; }
S::Dst dout(uint32_t o, uint8_t mask = S::kMaskAll) { return {S::File::kOutput, mask, false, 0, o, S::kNoRel}; }
S::Src immsrc(uint32_t i, uint8_t s = S::kSwzId) { return {S::File::kImm, s, false, false, 0, 0, i, S::kNoRel}; }
S::Src negv(S::Src x) { return x.neg = true, x; }
S::Src absv(S::Src x) { return x.abs = true, x; }
S::Src rel(S::Src x, uint32_t r, uint8_t c) { return x.rel = r, x.rel_comp = c, x; }

// Vertex module with position = in[0] and output 1 a generic varying
S::Module vs_module(uint32_t temps, uint32_t inputs, uint32_t cbuf_vec4s) {
    S::Module m;
    m.stage = S::Stage::kVertex;
    for (uint32_t i = 0; i < inputs; ++i) m.input(S::Sem::kGeneric, uint8_t(i));
    m.output(S::Sem::kPosition);
    m.output(S::Sem::kGeneric, 0);
    if (cbuf_vec4s) m.cbuf(0, cbuf_vec4s);
    m.temps = temps;
    m.emit(S::Op::kMov, dout(0), S::isrc(0));
    return m;
}

// NV4x fields beyond Tegra's: the 9-bit branch address and constants above 255
void test_words_nv40() {
    begin("nv40 words");
    uint32_t w[4];
    isa::Insn b;
    b.sop = isa::kSBra, b.target = 0x1ab;
    isa::encode(b, vp::kNv40.branch_bits, w);
    EXPECT(vpsim::Machine::field(w, 29, 9) == 0x1ab, "branch address %x", vpsim::Machine::field(w, 29, 9));
    isa::Insn c;
    c.vop = isa::kVMov, c.vdst = 0, c.vmask = 0xf, c.cidx = 467, c.s[0].type = isa::kConst;
    isa::encode(c, vp::kNv40.branch_bits, w);
    EXPECT(vpsim::Machine::field(w, 76, 10) == 467, "constant %u", vpsim::Machine::field(w, 76, 10));
}

// Fields of nouveau nv30_vertprog.h
void test_words_nv30() {
    begin("nv30 words");
    uint32_t w[4];
    isa::Insn c;
    c.vop = isa::kVMov, c.vdst = 3, c.vmask = 0x3, c.cidx = 200, c.s[0].type = isa::kConst;
    c.exp = vp::kNv30Tex, c.exp_vec = true;
    isa::encode_nv30(c, w);
    EXPECT((w[1] >> 23 & 31) == isa::kVMov, "VEC_OPCODE %u", w[1] >> 23 & 31);
    EXPECT((w[1] >> 14 & 0xff) == 200, "CONST_SRC %u", w[1] >> 14 & 0xff);
    EXPECT((w[0] >> 16 & 15) == 3, "DEST_TEMP_ID %u", w[0] >> 16 & 15);
    EXPECT((w[3] >> 20 & 15) == 0xc && (w[3] >> 12 & 15) == 0xc, "write masks %x", w[3]);
    EXPECT((w[3] >> 2 & 31) == vp::kNv30Tex && (w[3] & 0x800), "DEST %x", w[3]);
    isa::Insn b;
    b.sop = isa::kSBra, b.target = 0x1ab;
    isa::encode_nv30(b, w);
    EXPECT((w[1] >> 28) == (isa::kSBra & 15) && (w[0] & 1) == (isa::kSBra >> 4), "SCA_OPCODE %x %x", w[0], w[1]);
    EXPECT((w[3] >> 2 & 0x1ff) == 0x1ab, "IADDR %x", w[3] >> 2 & 0x1ff);
}

} // namespace

void test_cases();

int main(int argc, char** argv) {
    for (int i = 1; i < argc; ++i) {
        if (!std::strcmp(argv[i], "-v")) verbose = true;
        else if (!std::strcmp(argv[i], "-t") && i + 1 < argc) only = argv[++i];
        else seed = uint32_t(std::atoi(argv[i]));
    }
    struct Run {
        const char* name;
        const vp::Target* t;
        const vpsim::Config* c;
    };
    int total = 0;
    for (const Run& r : {Run{"tegra", &vp::kTegra, &vpsim::kTegra}, Run{"nv40", &vp::kNv40, &vpsim::kNv40},
                         Run{"nv30", &vp::kNv30, &vpsim::kNv30}}) {
        tgt = r.t, scfg = r.c;
        cases = checks = failures = 0;
        if (tegra()) test_words();
        else if (tgt == &vp::kNv40) test_words_nv40();
        else test_words_nv30();
        test_cases();
        std::printf("vp_test %s: %d cases, %d checks, %d failures\n", r.name, cases, checks, failures);
        total += failures;
    }
    return total ? 1 : 0;
}

void test_cases() {
    // ---- Ported from mesa-grate tests/grate_vp_test.cpp, its TGSI as GLSL, with its inputs and results
    {
        begin("grate transform");
        Built b;
        const char* vs = "#version 120\nuniform mat4 m;\nattribute vec4 p;\nattribute vec4 q;\nvarying vec4 c;\n"
                         "void main() { gl_Position = m * p; c = q; }\n";
        if (built(vs, b)) {
            vpsim::Machine s;
            if (run_fixed(b, {{{"m", {2, 0, 0, 0, 0, 2, 0, 0, 0, 0, 2, 0, 1, 2, 3, 1}}},
                              {{"p", {0.5f, -1.0f, 0.25f, 1.0f}}, {"q", {0.1f, 0.2f, 0.3f, 0.4f}}}},
                          s)) {
                expect_vec(s, vp::kPositionExport, {2.0f, 0.0f, 3.5f, 1.0f});
                expect_vec(s, export_of(b.vp, S::Sem::kGeneric, 0), {0.1f, 0.2f, 0.3f, 0.4f});
            }
        }
    }
    {
        begin("grate lighting immediates saturate");
        Built b;
        const char* vs = "#version 120\nuniform vec3 l;\nattribute vec4 p;\nattribute vec3 n;\n"
                         "void main() { gl_Position = p; float d = dot(normalize(n), l) * 2.0 + 0.5;\n"
                         "  gl_FrontColor = clamp(vec4(d, d, d, 0.0), 0.0, 1.0); }\n";
        if (built(vs, b)) {
            vpsim::Machine s;
            if (run_fixed(b, {{{"l", {0.0f, 0.6f, 0.8f}}}, {{"n", {0.0f, 3.0f, 4.0f}}}}, s))
                expect_vec(s, export_of(b.vp, S::Sem::kColor), {1.0f, 1.0f, 1.0f, 0.0f});
            EXPECT(b.vp.exports[export_of(b.vp, S::Sem::kColor)].clamped, "color export clamped by the program");
        }
    }
    {
        begin("grate saturated colors");
        Built b;
        const char* vs = "#version 120\nattribute vec4 p;\nvarying vec4 g;\n"
                         "void main() { gl_Position = p; gl_FrontColor = clamp(p, 0.0, 1.0); g = p; }\n";
        if (built(vs, b)) {
            EXPECT(b.vp.exports[export_of(b.vp, S::Sem::kColor)].clamped, "color clamped");
            EXPECT(!b.vp.exports[export_of(b.vp, S::Sem::kGeneric)].clamped, "generic not clamped");
            EXPECT(!b.vp.exports[vp::kPositionExport].clamped, "position not clamped");
        }
    }
    {
        begin("grate point size export");
        Built b;
        const char* vs = "#version 120\nattribute vec4 p;\nvarying vec4 g;\n"
                         "void main() { gl_Position = p; g = p.wzyx; gl_PointSize = 8.0; }\n";
        if (built(vs, b)) {
            EXPECT(b.vp.writes_psize, "writes point size");
            // NV4x: point size register 6, generic varying 0 in texcoord 9 (register 16)
            // NV3x: texcoord 7 (register 15)
            const uint32_t ps = tegra() ? vp::kPointSizeExport : vp::kNv40PointSize;
            const uint32_t gen = tegra() ? 2 : tgt == &vp::kNv40 ? vp::kNv40Tex + 9 : vp::kNv30Tex + 7;
            EXPECT(b.vp.exports_written == (1u | 1u << ps | 1u << gen), "exports written %x", b.vp.exports_written);
            EXPECT(b.vp.exports[ps].sem == S::Sem::kPointSize, "point size export %u", ps);
            EXPECT(export_of(b.vp, S::Sem::kGeneric) == int(gen), "generic varying in export %u", gen);
            if (tgt == &vp::kNv40) EXPECT(b.vp.result_en == (1u << 5 | vp::result_en_texcoord(9)), "result enable %x", b.vp.result_en);
            vpsim::Machine s;
            if (run_fixed(b, {{}, {{"p", {1, 2, 3, 4}}}}, s)) {
                expect_vec(s, int(ps), {8.0f}, 1);
                expect_vec(s, int(gen), {4, 3, 2, 1});
            }
        }
    }
    {
        begin("grate split fetches");
        Built b;
        const char* vs = "#version 120\nuniform vec4 a;\nuniform vec4 b;\nattribute vec4 p;\nattribute vec4 x;\n"
                         "attribute vec4 y;\nvarying vec4 g3;\nvarying vec4 g1;\n"
                         "void main() { gl_Position = p; g3 = a * b; g1 = x + y; }\n";
        if (built(vs, b)) {
            vpsim::Machine s;
            if (run_fixed(b, {{{"a", {1, 2, 3, 4}}, {"b", {0.5f, 0.25f, 2, 1}}},
                              {{"x", {1, 2, 3, 4}}, {"y", {0.5f, 0.5f, 0.5f, 0.5f}}}},
                          s)) {
                int g3 = -1, g1 = -1;
                // varyings are numbered by the linker; tell them apart by value
                for (uint32_t x = 1; x < b.vp.exports.size(); ++x) {
                    if (close(s.exports[x][0], 0.5f, 1e-6f, 1e-6f)) g3 = int(x);
                    if (close(s.exports[x][0], 1.5f, 1e-6f, 1e-6f)) g1 = int(x);
                }
                expect_vec(s, g3, {0.5f, 0.5f, 6.0f, 4.0f});
                expect_vec(s, g1, {1.5f, 2.5f, 3.5f, 4.5f});
            }
        }
    }
    {
        begin("grate nouveau expansions");
        Built b;
        const char* vs = "#version 120\nattribute vec4 p;\nattribute vec4 a;\nvarying vec4 g;\n"
                         "uniform vec4 k;\n"
                         "void main() { gl_Position = p; g = vec4(dot(a.xy, k.xy), mix(a.y, a.x, k.z),\n"
                         "  pow(k.w, k.y), ceil(k.x)); }\n";
        if (built(vs, b)) {
            vpsim::Machine s;
            if (run_fixed(b, {{{"k", {0.25f, 3.0f, 0.5f, 2.0f}}}, {{"a", {4.0f, 2.0f, 0, 0}}}}, s))
                expect_vec(s, export_of(b.vp, S::Sem::kGeneric), {7.0f, 3.0f, 8.0f, 1.0f}, 0xf, 2e-5f);
        }
    }
    {
        begin("grate instance id");
        Built b;
        const char* vs = "#version 120\n#extension GL_ARB_draw_instanced : require\nuniform vec4 k;\nattribute vec4 p;\n"
                         "varying vec4 g;\nvoid main() { gl_Position = p; g = float(gl_InstanceIDARB) * k + k; }\n";
        if (built(vs, b)) {
            uint32_t slots = 0;
            for (const vp::Const& c : b.vp.consts) slots += c.kind == vp::ConstKind::kInstanceId;
            EXPECT(slots == 1, "instance id slots %u", slots);
            vpsim::Machine s;
            Fixed fx{{{"k", {0.5f, 1.0f, 2.0f, 0.25f}}}, {}, 3};
            if (run_fixed(b, fx, s)) expect_vec(s, export_of(b.vp, S::Sem::kGeneric), {2.0f, 4.0f, 8.0f, 1.0f});
        }
    }
    {
        begin("grate instance id u2f");
        Built b;
        const char* vs = "#version 130\n#extension GL_ARB_draw_instanced : require\nin vec4 p;\nout vec4 g;\n"
                         "void main() { gl_Position = p; g = float(uint(gl_InstanceID)) * p; }\n";
        if (built(vs, b)) {
            vpsim::Machine s;
            Fixed fx{{}, {{"p", {1.0f, 2.0f, 0.5f, 1.0f}}}, 5};
            if (run_fixed(b, fx, s)) expect_vec(s, export_of(b.vp, S::Sem::kGeneric), {5.0f, 10.0f, 2.5f, 5.0f});
        }
    }
    {
        begin("grate dual issue");
        Built b;
        const char* vs = "#version 120\nattribute vec4 p;\nattribute vec4 q;\nvarying vec4 g;\n"
                         "void main() { vec4 t = p * p; float r = 1.0 / p.w; gl_Position = p; g = t + r; }\n";
        if (built(vs, b)) {
            uint32_t pairs = 0;
            for (uint32_t i = 0; i < b.vp.insns(); ++i) {
                const uint32_t* w = &b.vp.words[i * 4];
                const uint32_t vop = (w[1] >> 22) & 31, sop = (w[1] >> 27) & 31;
                pairs += vop && sop;
            }
            EXPECT(pairs >= 1, "no vector and scalar pair in %u instructions", b.vp.insns());
            vpsim::Machine s;
            if (run_fixed(b, {{}, {{"p", {1, 2, 3, 4}}, {"q", {4, 0, 0, 0}}}}, s))
                expect_vec(s, export_of(b.vp, S::Sem::kGeneric), {1.25f, 4.25f, 9.25f, 16.25f});
        }
    }
    {
        begin("grate if else");
        Built b;
        const char* vs = "#version 120\nuniform float k;\nattribute vec4 p;\nvarying vec4 g;\n"
                         "void main() { gl_Position = p; vec4 t; if (p.x < k) t = vec4(1.0); else t = vec4(2.0); g = t; }\n";
        if (built(vs, b)) {
            vpsim::Machine lo, hi;
            if (run_fixed(b, {{{"k", {0.5f}}}, {{"p", {0.25f, 0, 0, 1}}}}, lo))
                expect_vec(lo, export_of(b.vp, S::Sem::kGeneric), {1, 1, 1, 1});
            if (run_fixed(b, {{{"k", {0.5f}}}, {{"p", {0.75f, 0, 0, 1}}}}, hi))
                expect_vec(hi, export_of(b.vp, S::Sem::kGeneric), {2, 2, 2, 2});
        }
    }
    {
        begin("grate loop break");
        Built b;
        const char* vs = "#version 120\nuniform float n;\nattribute vec4 p;\nvarying vec4 g;\n"
                         "void main() { gl_Position = p; vec4 t = vec4(0.0); float i = 0.0;\n"
                         "  while (true) { if (i >= n) break; t += 0.5; i += 1.0; } g = t; }\n";
        if (built(vs, b))
            for (uint32_t n = 0; n < 4; ++n) {
                vpsim::Machine s;
                if (run_fixed(b, {{{"n", {float(n)}}}, {}}, s)) {
                    const float v = 0.5f * float(n);
                    expect_vec(s, export_of(b.vp, S::Sem::kGeneric), {v, v, v, v});
                }
            }
    }
    {
        begin("grate indirect const");
        Built b;
        const char* vs = "#version 120\nuniform vec4 c[8];\nattribute vec4 p;\nattribute vec4 q;\nvarying vec4 g;\n"
                         "void main() { gl_Position = p; g = c[int(q.x) + 2] + c[0]; }\n";
        if (built(vs, b))
            for (uint32_t n = 0; n < 4; ++n) {
                std::vector<float> cv;
                for (uint32_t i = 0; i < 8; ++i)
                    for (uint32_t k = 0; k < 4; ++k) cv.push_back(float(i) * 10.0f + float(k));
                vpsim::Machine s;
                if (run_fixed(b, {{{"c", cv}}, {{"q", {float(n) + 0.75f, 0, 0, 0}}}}, s)) {
                    const float base = float(n + 2) * 10.0f;
                    expect_vec(s, export_of(b.vp, S::Sem::kGeneric), {base, base + 2, base + 4, base + 6});
                }
            }
    }
    {
        begin("grate loop attrib count");
        Built b;
        const char* vs = "#version 120\nattribute vec4 p;\nattribute vec4 color;\n"
                         "void main() { gl_Position = p; vec3 c = color.xyz;\n"
                         "  for (int i = 0; i < int(color.w); i++) c = c.yzx;\n"
                         "  gl_FrontColor = vec4(clamp(c, 0.0, 1.0), 1.0); }\n";
        if (built(vs, b))
            for (uint32_t n = 0; n < 4; ++n) {
                vpsim::Machine s;
                if (run_fixed(b, {{}, {{"p", {0, 0, 0, 1}}, {"color", {1, 0, 0, float(n) + 0.5f}}}}, s)) {
                    const float rgb[3][3] = {{1, 0, 0}, {0, 0, 1}, {0, 1, 0}};
                    const float* e = rgb[n % 3];
                    expect_vec(s, export_of(b.vp, S::Sem::kColor), {e[0], e[1], e[2]}, 7);
                }
            }
    }
    {
        begin("grate cmp trunc");
        Built b;
        const char* vs = "#version 130\nin vec4 p;\nout vec4 g0;\nout vec4 g1;\n"
                         "void main() { gl_Position = p; g0 = mix(vec4(2.0), vec4(1.0), lessThan(p, vec4(0.0)));\n"
                         "  g1 = trunc(p); }\n";
        if (built(vs, b)) {
            vpsim::Machine s;
            if (run_fixed(b, {{}, {{"p", {-0.5f, 0.5f, -2.75f, 3.25f}}}}, s)) {
                bool a = false, t = false;
                for (uint32_t x = 1; x < b.vp.exports.size(); ++x) {
                    if (s.exports[x][0] == 1.0f && s.exports[x][1] == 2.0f) {
                        expect_vec(s, int(x), {1.0f, 2.0f, 1.0f, 2.0f});
                        a = true;
                    } else if (s.exports[x][2] == -2.0f) {
                        expect_vec(s, int(x), {0.0f, 0.0f, -2.0f, 3.0f});
                        t = true;
                    }
                }
                EXPECT(a && t, "select %d trunc %d", a, t);
            }
        }
    }
    {
        // ioq3 lightall with tcGen: the untaken branch reads a uniform; texture coordinates must come from the attribute
        begin("grate q3 tcgen select");
        Built b;
        const char* vs =
            "#version 120\n"
            "uniform vec3 u_LocalViewOrigin;\nuniform int u_TCGen0;\nuniform int u_DeformGen;\n"
            "uniform float u_DeformParams[5];\nuniform float u_Time;\nuniform vec4 u_BaseColor;\nuniform vec4 u_VertColor;\n"
            "uniform mat4 u_ModelViewProjectionMatrix;\n"
            "attribute vec3 attr_Position;\nattribute vec3 attr_Normal;\nattribute vec4 attr_Color;\n"
            "attribute vec4 attr_TexCoord0;\nvarying vec2 var_DiffuseTex;\nvarying vec4 var_Color;\n"
            "float wave(int func, float base, float amp, float phase, float freq) {\n"
            "  float v = phase + u_Time * freq; float r;\n"
            "  if (func == 1) r = sin(v * 6.283185307);\n"
            "  else if (func == 2) r = sign(fract(0.5 - v));\n"
            "  else if (func == 3) r = abs(fract(v + 0.75) - 0.5) * 4.0 - 1.0;\n"
            "  else if (func == 4) r = fract(v);\n"
            "  else if (func == 5) r = 1.0 - fract(v);\n"
            "  else r = sin(v);\n"
            "  return r * amp + base; }\n"
            "vec3 deform(vec3 pos, vec3 normal) {\n"
            "  if (u_DeformGen == 0) return pos;\n"
            "  float s = wave(u_DeformGen, u_DeformParams[0], u_DeformParams[1],\n"
            "    u_DeformParams[2] + dot(pos, vec3(u_DeformParams[4])), u_DeformParams[3]);\n"
            "  return pos + normal * s; }\n"
            "void main() {\n"
            "  vec3 position = deform(attr_Position, attr_Normal);\n"
            "  gl_Position = u_ModelViewProjectionMatrix * vec4(position, 1.0);\n"
            "  vec2 tex = attr_TexCoord0.st;\n"
            "  if (u_TCGen0 == 4) tex = u_LocalViewOrigin.yz;\n"
            "  var_DiffuseTex = tex;\n"
            "  var_Color = u_VertColor * attr_Color + u_BaseColor; }\n";
        if (built(vs, b)) {
            vpsim::Machine s;
            Fixed fx{{{"u_LocalViewOrigin", {0.1f, 0.6f, 0.2f}}, {"u_TCGen0", {3}}, {"u_DeformGen", {0}},
                      {"u_ModelViewProjectionMatrix", {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1}}},
                     {{"attr_Position", {0.1f, 0.2f, 0.3f}}, {"attr_TexCoord0", {0.3f, 0.7f, 0.0f, 1.0f}}}};
            if (run_fixed(b, fx, s)) {
                int x = -1;
                for (uint32_t e = 1; e < b.vp.exports.size(); ++e)
                    if (b.vp.exports[e].mask == 3) x = int(e);
                expect_vec(s, x, {0.3f, 0.7f}, 3);
            }
        }
        diff({"q3 tcgen differential", vs, [](const S::glsl::Program& p, Env& e, std::mt19937& r) {
                  set_uniform(p, e, "u_TCGen0", {float(r() % 6)}, true);
                  set_uniform(p, e, "u_DeformGen", {float(r() % 7)}, true);
              }, nullptr, 2e-4f, 2e-4f, 32, 6});
    }
    {
        begin("grate rejects unknown output");
        S::Module m;
        m.stage = S::Stage::kVertex;
        m.output(S::Sem::kPosition);
        m.output(S::Sem::kViewport);
        vp::Program p;
        const char* why = nullptr;
        EXPECT(!vp::compile(m, *tgt, p, &why) && why, "viewport index output compiled");
    }

    // ---- Differential tests against the IR interpreter
    diff({"transform", "#version 120\nuniform mat4 mvp;\nattribute vec4 pos;\nattribute vec4 col;\nvarying vec4 c;\n"
                       "void main() { gl_Position = mvp * pos; c = col; }\n"});
    diff({"fixed function builtins",
          "#version 120\n"
          "void main() { gl_Position = gl_ModelViewProjectionMatrix * gl_Vertex;\n"
          "  gl_TexCoord[0] = gl_TextureMatrix[0] * gl_MultiTexCoord0; gl_FrontColor = gl_Color;\n"
          "  gl_FogFragCoord = (gl_ModelViewMatrix * gl_Vertex).z; }\n"});
    diff({"ff lighting",
          "#version 120\n"
          "uniform vec3 lpos;\nuniform vec4 amb, dif, spec;\nuniform float shin;\n"
          "void main() {\n"
          "  vec4 ec = gl_ModelViewMatrix * gl_Vertex;\n"
          "  vec3 n = normalize(gl_NormalMatrix * gl_Normal);\n"
          "  vec3 l = normalize(lpos - ec.xyz);\n"
          "  vec3 h = normalize(l + vec3(0.0, 0.0, 1.0));\n"
          "  float nl = max(dot(n, l), 0.0);\n"
          "  float nh = max(dot(n, h), 0.0);\n"
          "  float sp = nl > 0.0 ? pow(nh, abs(shin) * 8.0 + 1.0) : 0.0;\n"
          "  gl_FrontColor = clamp(amb + dif * nl + spec * sp, 0.0, 1.0);\n"
          "  gl_Position = gl_ProjectionMatrix * ec; }\n",
          nullptr, nullptr, 3e-4f, 3e-4f});
    diff({"if else nested",
          "#version 120\nuniform vec4 k;\nattribute vec4 p;\nvarying vec4 g;\n"
          "void main() { vec4 t = p;\n"
          "  if (p.x > k.x) { t.x = p.y * 2.0; if (p.z < k.y) t.yz *= 3.0; else t.w = -1.0; }\n"
          "  else if (p.y > k.z) t = t.wzyx; else { t += k; }\n"
          "  g = t; gl_Position = p; }\n"});
    diff({"loop uniform count",
          "#version 120\nuniform int n;\nuniform vec4 c[8];\nattribute vec4 p;\nvarying vec4 g;\n"
          "void main() { vec4 a = vec4(0.0);\n"
          "  for (int i = 0; i < n; i++) a = a * 0.5 + c[i];\n"
          "  g = a; gl_Position = p; }\n",
          [](const S::glsl::Program& p, Env& e, std::mt19937& r) { set_uniform(p, e, "n", {float(r() % 11)}, true); },
          nullptr, 2e-5f, 2e-5f, 16, 8});
    diff({"loop break continue",
          "#version 120\nuniform int n;\nattribute vec4 p;\nvarying vec4 g;\n"
          "void main() { vec4 a = vec4(0.0); float s = 0.0;\n"
          "  for (int i = 0; i < 16; i++) {\n"
          "    if (i == n) break;\n"
          "    s += 1.0;\n"
          "    if (p.x * float(i) > 1.0) continue;\n"
          "    a += p * float(i);\n"
          "  }\n"
          "  g = a + s; gl_Position = p; }\n",
          [](const S::glsl::Program& p, Env& e, std::mt19937& r) { set_uniform(p, e, "n", {float(r() % 20)}, true); },
          nullptr, 2e-5f, 2e-5f, 16, 8});
    diff({"nested loops",
          "#version 120\nuniform int n;\nattribute vec4 p;\nvarying vec4 g;\n"
          "void main() { vec4 a = vec4(0.0);\n"
          "  for (int i = 0; i < 4; i++) for (int j = 0; j < i + n; j++) { if (j > 5) break; a.x += float(i * j); a.yzw += p.yzw; }\n"
          "  g = a; gl_Position = p; }\n",
          [](const S::glsl::Program& p, Env& e, std::mt19937& r) { set_uniform(p, e, "n", {float(r() % 6)}, true); },
          nullptr, 2e-5f, 2e-5f, 8, 6});
    diff({"while do-while",
          "#version 120\nattribute vec4 p;\nvarying vec4 g;\n"
          "void main() { float x = abs(p.x) * 10.0; float k = 0.0;\n"
          "  while (x > 1.0) { x *= 0.5; k += 1.0; }\n"
          "  vec4 v = p; do { v = v.yzwx * 1.5; k -= 1.0; } while (k > 0.0);\n"
          "  g = vec4(x, k, v.xy); gl_Position = p; }\n"});
    diff({"early return",
          "#version 120\nuniform vec4 k;\nattribute vec4 p;\nvarying vec4 g;\n"
          "void main() { gl_Position = p; g = k;\n"
          "  if (p.x > 0.5) { g = p; return; }\n"
          "  g.x = p.y; }\n"});
    diff({"relative addressing attribute index",
          "#version 120\nuniform vec4 c[6];\nattribute vec4 p;\nattribute vec4 q;\nvarying vec4 g;\n"
          "void main() { int i = int(q.x * 4.0); g = c[i] + c[i + 1].wzyx * c[2]; gl_Position = p; }\n",
          nullptr, [](Vtx& v, std::mt19937& r) { v.a[1][0] = float(int(r() % 13) - 4) * 0.25f; }});
    diff({"skinning",
          "#version 120\nuniform mat4 bones[4];\nuniform mat4 vp;\nattribute vec4 pos;\nattribute vec4 idx;\nattribute vec4 wt;\n"
          "varying vec4 g;\n"
          "void main() { vec4 p = vec4(0.0);\n"
          "  for (int k = 0; k < 2; k++) p += wt[k] * (bones[int(idx[k])] * pos);\n"
          "  gl_Position = vp * p; g = wt; }\n",
          nullptr,
          [](Vtx& v, std::mt19937& r) {
              v.a[1][0] = float(r() % 4), v.a[1][1] = float(r() % 4);
          },
          1e-4f, 1e-4f});
    diff({"relative out of range",
          "#version 120\nuniform vec4 c[3];\nuniform vec4 d;\nattribute vec4 p;\nvarying vec4 g;\n"
          "void main() { g = c[int(p.x * 3.0)] + d; gl_Position = p; }\n",
          nullptr, [](Vtx& v, std::mt19937& r) { v.a[0][0] = float(int(r() % 15) - 7) * 0.5f; }});
    diff({"instance id",
          "#version 120\n#extension GL_ARB_draw_instanced : require\nuniform vec4 off[4];\nattribute vec4 p;\nvarying vec4 g;\n"
          "void main() { gl_Position = p + off[gl_InstanceIDARB - (gl_InstanceIDARB / 4) * 4];\n"
          "  g = vec4(float(gl_InstanceIDARB)); }\n",
          nullptr, nullptr, 2e-5f, 2e-5f, 8, 6});
    diff({"builtins",
          "#version 120\nattribute vec4 p;\nattribute vec4 q;\nvarying vec4 g0, g1, g2, g3, g4, g5;\n"
          "void main() { gl_Position = p;\n"
          "  g0 = vec4(abs(p.x), sign(p.y), floor(p.z), ceil(p.w));\n"
          "  g1 = vec4(fract(p.x), mod(p.y, 0.75), min(p.z, q.z), max(p.w, q.w));\n"
          "  g2 = vec4(clamp(p.x, -0.5, 0.5), mix(p.y, q.y, 0.3), step(q.z, p.z), smoothstep(-1.0, 1.0, p.w));\n"
          "  g3 = vec4(length(p.xyz), distance(p, q), normalize(q.xy));\n"
          "  g4 = vec4(cross(p.xyz, q.xyz), dot(p, q));\n"
          "  g5 = vec4(reflect(p.xyz, normalize(q.xyz)), faceforward(p.x, q.x, p.y)); }\n",
          nullptr, nullptr, 1e-4f, 1e-4f});
    diff({"transcendentals",
          "#version 120\nattribute vec4 p;\nvarying vec4 g0, g1, g2;\n"
          "void main() { gl_Position = p; vec4 a = abs(p) + 0.25;\n"
          "  g0 = vec4(exp2(p.x), log2(a.y), exp(p.z), log(a.w));\n"
          "  g1 = vec4(sqrt(a.x), inversesqrt(a.y), pow(a.z, p.w), 1.0 / a.w);\n"
          "  g2 = vec4(sin(p.x), cos(p.y), tan(p.z * 0.5), p.w / a.x); }\n",
          nullptr, nullptr, 1e-4f, 1e-4f});
    diff({"inverse trigonometry",
          "#version 120\nattribute vec4 p;\nvarying vec4 g;\n"
          "void main() { gl_Position = p; vec4 c = clamp(p * 0.5, -1.0, 1.0);\n"
          "  g = vec4(asin(c.x), acos(c.y), atan(p.z), atan(p.w, p.x)); }\n",
          nullptr, nullptr, 1e-3f, 1e-3f});
    diff({"round trunc 130",
          "#version 130\nin vec4 p;\nout vec4 g0, g1;\n"
          "void main() { gl_Position = p; vec4 s = p * 4.0;\n"
          "  g0 = round(s); g1 = vec4(trunc(s.xy), roundEven(s.zw)); }\n",
          nullptr, [](Vtx& v, std::mt19937& r) {
              for (uint32_t c = 0; c < 4; ++c) v.a[0][c] = float(int(r() % 33) - 16) * 0.125f; // halves included
          }});
    diff({"integer arithmetic",
          "#version 130\nuniform int a;\nuniform ivec4 b;\nin vec4 p;\nout vec4 g0, g1;\n"
          "void main() { gl_Position = p; ivec4 i = ivec4(p * 8.0);\n"
          "  ivec4 j = i * b + a - ivec4(3, 2, 1, 0);\n"
          "  ivec4 k = max(min(j, ivec4(5)), -i) + abs(i);\n"
          "  g0 = vec4(j); g1 = vec4(k) + vec4(lessThan(i, b)) + vec4(i.x == a, i.y != b.y, i.z >= 0, -i.w);\n"
          "}\n"});
    diff({"integer shifts by constants",
          "#version 130\nin vec4 p;\nout vec4 g;\n"
          "void main() { gl_Position = p; ivec4 i = ivec4(p * 100.0);\n"
          "  g = vec4(i.x << 3, i.y >> 2, (i.z * i.z) >> 1, i.w << 1); }\n"});
    diff({"unsigned",
          "#version 130\nuniform uint u;\nin vec4 p;\nout vec4 g;\n"
          "void main() { gl_Position = p; uint x = uint(abs(p.x) * 50.0);\n"
          "  g = vec4(float(x + u), float(x < u), float(max(x, u)), float(x >> 1u)); }\n",
          [](const S::glsl::Program& p, Env& e, std::mt19937& r) { set_uniform(p, e, "u", {float(r() % 60)}, true); }});
    diff({"boolean logic",
          "#version 120\nuniform bool f;\nuniform vec4 k;\nattribute vec4 p;\nvarying vec4 g0, g1;\n"
          "void main() { gl_Position = p;\n"
          "  bool a = p.x > k.x, b = p.y < k.y, c = p.z == p.z;\n"
          "  bool d = (a && b) || (!a && f) ^^ c;\n"
          "  bvec4 v = greaterThan(p, k);\n"
          "  g0 = vec4(float(d), float(any(v)), float(all(v)), float(a ^^ b));\n"
          "  g1 = d ? p : k; if (f && !b) g1.x = 9.0; }\n"});
    diff({"ternary vectors",
          "#version 120\nattribute vec4 p;\nattribute vec4 q;\nvarying vec4 g;\n"
          "void main() { gl_Position = p; vec4 a = p.x > q.x ? p * 2.0 : q - 1.0;\n"
          "  vec4 b = mix(p, q, vec4(lessThan(p, q)));\n"
          "  g = a + b + vec4(p.y < 0.0 ? 1.0 : -1.0); }\n"});
    diff({"temp array dynamic",
          "#version 120\nattribute vec4 p;\nvarying vec4 g;\n"
          "void main() { gl_Position = p; vec4 a[4];\n"
          "  for (int i = 0; i < 4; i++) a[i] = p * float(i + 1);\n"
          "  int j = int(abs(p.x) * 2.0); a[j] = vec4(-1.0);\n"
          "  int k = int(abs(p.y) * 3.0);\n"
          "  g = a[k] + a[3 - k / 2]; }\n"});
    diff({"temp float array",
          "#version 120\nattribute vec4 p;\nvarying vec4 g;\n"
          "void main() { gl_Position = p; float f[6];\n"
          "  for (int i = 0; i < 6; i++) f[i] = p[i - (i / 4) * 4] + float(i);\n"
          "  int j = int(abs(p.z) * 3.0);\n"
          "  g = vec4(f[j], f[5 - j], f[j / 2], f[0]); }\n"});
    diff({"point size",
          "#version 120\nuniform float base;\nattribute vec4 p;\nvarying vec4 g;\n"
          "void main() { gl_Position = p; gl_PointSize = base + abs(p.z) * 4.0; g = p; }\n"});
    diff({"writemasks swizzles",
          "#version 120\nattribute vec4 p;\nattribute vec4 q;\nvarying vec4 g;\nvarying vec3 h;\nvarying float s;\n"
          "void main() { gl_Position = p; vec4 t = q; t.yw = p.xx * q.zy; t.x = -t.w; t.z = t.y + p.w;\n"
          "  g = t.wzyx; h = (t * -2.0).xxy + abs(p.zyx); s = t.x * t.y * t.z; }\n"});
    diff({"division",
          "#version 120\nuniform vec4 k;\nattribute vec4 p;\nattribute vec4 q;\nvarying vec4 g0, g1;\n"
          "void main() { gl_Position = p; vec4 d = abs(q) + 0.5;\n"
          "  g0 = p / d; g1 = vec4(p.x / 3.0, p.yz / d.ww, k.w / d.x); }\n",
          nullptr, nullptr, 1e-4f, 1e-4f});
    const char* pressure =
          "#version 120\nattribute vec4 p;\nattribute vec4 q;\nvarying vec4 g;\n"
          "void main() { gl_Position = p;\n"
          "  vec4 a0 = p * 1.1, a1 = q * 1.2, a2 = a0 + a1, a3 = a0 * a1, a4 = a2.yzwx, a5 = a3.zwxy;\n"
          "  vec4 a6 = a4 + p, a7 = a5 - q, a8 = a6 * a7, a9 = a8 + a0, a10 = a9 * 0.5, a11 = a10 + a1;\n"
          "  vec4 b0 = a11 + a2, b1 = b0 * a3, b2 = b1 + a4, b3 = b2 - a5, b4 = b3 * a6, b5 = b4 + a7;\n"
          "  vec4 b6 = b5 * 0.25 + a8, b7 = b6 + a9, b8 = b7 - a10;\n"
          "  g = a0 + a1 + a2 + a3 + a4 + a5 + a6 + a7 + a8 + a9 + a10 + a11 + b0 + b1 + b2 + b3 + b4 + b5 + b6 + b7 + b8; }\n";
    if (tgt->temps >= 32) diff({"register pressure", pressure, nullptr, nullptr, 1e-3f, 1e-3f});
    else refuse("register pressure", pressure, "temporaries"); // NV3x: 15 temps, about 20 values live
    {
        const char* many = "#version 120\nuniform mat4 m;\nattribute vec4 p;\nvarying vec4 v0, v1, v2, v3, v4, v5, v6, v7, v8, v9, v10, v11, v12, v13;\n"
                           "void main() { gl_Position = m * p; v0 = p; v1 = p * 2.0; v2 = p.wzyx; v3 = m[0]; v4 = m[1]; v5 = m[2] * p.x;\n"
                           "  v6 = vec4(1.0); v7 = -p; v8 = abs(p); v9 = p + 1.0; v10 = m[3]; v11 = p * p; v12 = p.xxyy; v13 = p.zzww; }\n";
        if (tegra()) diff({"many varyings", many});
        else refuse("many varyings", many, "more varyings than texcoords"); // NV4x: 10 texcoords
    }
    diff({"clip distances",
          "#version 130\nuniform vec4 pl[6];\nin vec4 p;\nout vec4 g;\n"
          "void main() { gl_Position = p; g = p.wzyx; gl_ClipDistance[0] = dot(p, pl[0]); gl_ClipDistance[1] = dot(p, pl[1]);\n"
          "  gl_ClipDistance[2] = dot(p, pl[2]); gl_ClipDistance[3] = dot(p, pl[3]); gl_ClipDistance[4] = dot(p, pl[4]);\n"
          "  gl_ClipDistance[5] = dot(p, pl[5]); }\n"});
    diff({"clip distances, fog and point size",
          "#version 130\nuniform vec4 pl[4];\nin vec4 p;\n"
          "void main() { gl_Position = p; gl_FogFragCoord = p.w * 2.0; gl_PointSize = abs(p.x) + 1.0;\n"
          "  gl_ClipDistance[3] = dot(p, pl[3]); gl_ClipDistance[1] = dot(p, pl[1]);\n"
          "  if (p.y > 0.5) { gl_ClipDistance[0] = -1.0; return; }\n  gl_ClipDistance[0] = dot(p, pl[0]); }\n"});
    if (!tegra()) {
        // distances beyond the six slots: dropped, or packed into the slots by clip_keep, at most six of them
        std::string eight = "#version 130\nuniform vec4 pl[8];\nin vec4 p;\nvoid main() { gl_Position = p;\n";
        for (int i = 0; i < 8; ++i) eight += "  gl_ClipDistance[" + std::to_string(i) + "] = dot(p, pl[" + std::to_string(i) + "]);\n";
        eight += "}\n";
        diff({"eight clip distances, six kept", eight});
        g_clip_keep = 0xe5;
        diff({"eight clip distances, 0, 2, 5-7 kept", eight});
        g_clip_keep = 0xc0;
        diff({"clip distances 6 and 7 kept", "#version 130\nin vec4 p;\nvoid main() { gl_Position = p; gl_ClipDistance[0] = p.x;\n"
                                              "  gl_ClipDistance[6] = p.y; gl_ClipDistance[7] = p.z; }\n"});
        g_clip_keep = 0x7f;
        refuse("seven clip distances kept", eight, "clip distances");
        g_clip_keep = 0x3f;
    }
    if (tgt == &vp::kNv40) {
        std::string vs = "#version 120\nuniform int n;\nattribute vec4 p;\nvarying vec4 g;\nvoid main() { vec4 a = p;\n";
        for (int i = 0; i < 140; ++i) vs += "  a = a * a.yzwx + p.wzyx;\n";
        vs += "  for (int i = 0; i < n + 4; ++i) a = a * 0.5 + p;\n  g = a; gl_Position = p; }\n";
        diff({"branch beyond instruction 255", vs, nullptr, nullptr, 1e-3f, 1e-3f});
    }
    if (tgt == &vp::kNv30)
        diff({"eight varyings and colours",
              "#version 120\nuniform mat4 m;\nattribute vec4 p;\nvarying vec4 v0, v1, v2, v3, v4, v5, v6, v7;\n"
              "void main() { gl_Position = m * p; v0 = p; v1 = p * 2.0; v2 = p.wzyx; v3 = m[0]; v4 = m[1]; v5 = m[2] * p.x;\n"
              "  v6 = vec4(1.0); v7 = -p; gl_FrontColor = p.yxzw; gl_FrontSecondaryColor = m[3];\n"
              "  gl_BackColor = -p; gl_BackSecondaryColor = p * 0.5; gl_FogFragCoord = p.z; }\n"});
    if (tgt == &vp::kNv40) {
        diff({"ten varyings and colours",
              "#version 120\nuniform mat4 m;\nattribute vec4 p;\nvarying vec4 v0, v1, v2, v3, v4, v5, v6, v7, v8, v9;\n"
              "void main() { gl_Position = m * p; v0 = p; v1 = p * 2.0; v2 = p.wzyx; v3 = m[0]; v4 = m[1]; v5 = m[2] * p.x;\n"
              "  v6 = vec4(1.0); v7 = -p; v8 = abs(p); v9 = p + 1.0; gl_FrontColor = p.yxzw; gl_FrontSecondaryColor = m[3];\n"
              "  gl_BackColor = -p; gl_BackSecondaryColor = p * 0.5; gl_FogFragCoord = p.z; }\n"});
        refuse("varyings collide with texcoords",
               "#version 120\nattribute vec4 p;\nvarying vec4 v0, v1, v2, v3, v4, v5, v6, v7, v8, v9;\n"
               "void main() { gl_Position = p; v0 = p; v1 = p * 2.0; v2 = -p; v3 = p.yxwz; v4 = p * p; v5 = p.xxyy; v6 = p.zzww;\n"
               "  v7 = p + 1.0; v8 = abs(p); v9 = p - 1.0; gl_TexCoord[0] = p * 3.0; }\n", "texcoord");
    }

    // ---- Hand-built IR
    {
        S::Module m = vs_module(2, 2, 2); // condition from component z folds into the comparison
        m.emit(S::Op::kSlt, dreg(0, 4), S::isrc(0), S::csrc(0, 0));
        m.emit(S::Op::kIf, {}, S::rsrc(0, S::swz_rep(2)));
        m.emit(S::Op::kMov, dout(1), S::isrc(1));
        m.emit(S::Op::kElse);
        m.emit(S::Op::kMov, dout(1), S::csrc(0, 1));
        m.emit(S::Op::kEndIf);
        diff_ir("ir condition in z", m);
    }
    {
        S::Module m = vs_module(2, 2, 2); // select straight to an export, with modifiers
        m.emit(S::Op::kSlt, dreg(0), S::isrc(0), S::isrc(1));
        m.emit(S::Op::kSel, dout(1), S::rsrc(0), negv(S::isrc(1, S::swz(3, 2, 1, 0))), absv(S::csrc(0, 1)));
        diff_ir("ir select to export", m);
    }
    {
        S::Module m = vs_module(2, 2, 8); // two relative constant addresses in one operation
        m.emit(S::Op::kF2I, dreg(0, 3), S::isrc(1));
        m.emit(S::Op::kMad, dout(1), rel(S::csrc(0, 1), 0, 0), rel(S::csrc(0, 2, S::swz(1, 2, 3, 0)), 0, 1),
               rel(S::csrc(0, 0), 0, 0));
        diff_ir("ir two relative addresses", m, [](Env&, std::vector<Vtx>& vs, std::mt19937& r) {
            for (Vtx& v : vs) v.a[1][0] = float(int(r() % 14) - 4), v.a[1][1] = float(int(r() % 14) - 4);
        });
    }
    {
        S::Module m = vs_module(2, 2, 1); // scalar operations per component group reading their own destination
        m.emit(S::Op::kAdd, dreg(0), S::isrc(1), S::csrc(0, 0));
        m.emit(S::Op::kRcp, dreg(0), S::rsrc(0, S::swz(3, 2, 1, 0)));
        m.emit(S::Op::kPow, dreg(1), absv(S::rsrc(0)), S::isrc(1, S::swz(1, 1, 0, 2)));
        m.emit(S::Op::kExp2, dreg(0, 0x6), S::rsrc(0, S::swz(0, 0, 3, 3)));
        m.emit(S::Op::kAdd, dout(1), S::rsrc(0), S::rsrc(1));
        diff_ir("ir scalar groups", m);
    }
    {
        S::Module m = vs_module(2, 2, 0); // scalar operation written to an export
        m.emit(S::Op::kRsq, dout(1, 0xb), absv(S::isrc(1, S::swz(1, 1, 2, 2))));
        m.emit(S::Op::kMov, dout(1, 0x4), S::isrc(1));
        diff_ir("ir scalar export", m);
    }
    {
        S::Module m = vs_module(6, 2, 0); // relative temp writes and reads, out of range ones too
        m.array(1, 4);
        m.emit(S::Op::kF2I, dreg(0, 3), S::isrc(1));
        for (uint32_t k = 0; k < 4; ++k) m.emit(S::Op::kMov, dreg(1 + k), S::isrc(0, S::swz_rep(uint8_t(k))));
        S::Dst d = dreg(2, 0x5);
        d.rel = 0, d.rel_comp = 1;
        m.emit(S::Op::kMul, d, S::isrc(1), S::isrc(0));
        m.emit(S::Op::kAdd, dout(1), rel(S::rsrc(1, S::swz(3, 1, 2, 0)), 0, 0), rel(S::rsrc(3), 0, 1));
        diff_ir("ir relative temps", m, [](Env&, std::vector<Vtx>& vs, std::mt19937& r) {
            for (Vtx& v : vs) v.a[1][0] = float(int(r() % 9) - 3), v.a[1][1] = float(int(r() % 9) - 4);
        });
    }
    {
        S::Module m = vs_module(3, 2, 0); // conversions of the integer kind
        m.emit(S::Op::kMul, dreg(2), S::isrc(1), immsrc(m.imm_f(7.5f, -9.25f, 100.0f, 3.0f)));
        m.emit(S::Op::kF2I, dreg(0), S::rsrc(2));
        m.emit(S::Op::kF2U, dreg(1), S::rsrc(2));
        m.emit(S::Op::kIMul, dreg(0), S::rsrc(0), S::rsrc(1, S::swz(1, 2, 3, 0)));
        m.emit(S::Op::kISub, dreg(0), S::rsrc(0), immsrc(m.imm_u(5, uint32_t(-7), 0, 1)));
        m.emit(S::Op::kI2F, dreg(2, 0x3), S::rsrc(0));
        m.emit(S::Op::kU2F, dreg(2, 0xc), S::rsrc(1));
        m.emit(S::Op::kMov, dout(1), S::rsrc(2));
        diff_ir("ir integer conversions", m);
    }
    {
        S::Module m = vs_module(2, 1, 0); // round half to even, floor, ceil, fract, sign of halves
        m.emit(S::Op::kMul, dreg(0), S::isrc(0), immsrc(m.imm_f(2.0f, 2.0f, 2.0f, 2.0f)));
        m.emit(S::Op::kFloor, dreg(0), S::rsrc(0));
        m.emit(S::Op::kMul, dreg(0), S::rsrc(0), immsrc(m.imm_f(0.5f, 0.5f, 0.5f, 0.5f)));
        m.emit(S::Op::kRound, dreg(1), S::rsrc(0));
        m.emit(S::Op::kCeil, dreg(1, 0x2), negv(S::rsrc(0)));
        m.emit(S::Op::kAdd, dout(1), S::rsrc(1), S::rsrc(0));
        diff_ir("ir round halves", m);
    }

    // ---- Refusals
    refuse("vertex id", "#version 130\nin vec4 p;\nvoid main() { gl_Position = p * float(gl_VertexID); }\n",
           "vertex input");
    refuse("vertex texture", "#version 120\nuniform sampler2D s;\nattribute vec4 p;\n"
                             "void main() { gl_Position = texture2DLod(s, p.xy, 0.0); }\n",
           "textures");
    refuse("integer division", "#version 130\nin vec4 p;\nvoid main() { int i = int(p.x * 9.0); gl_Position = vec4(i / int(p.y)); }\n",
           "integer division");
    refuse("integer bitwise", "#version 130\nin vec4 p;\nvoid main() { int i = int(p.x * 9.0); gl_Position = vec4(i & 6); }\n", "");
    refuse("variable shift", "#version 130\nin vec4 p;\nvoid main() { int i = int(p.x * 9.0); gl_Position = vec4(1 << i); }\n",
           "shift");
    refuse("bit reinterpretation", "#version 130\nin vec4 p;\nvoid main() { gl_Position = p * float(int(p.x) ^ int(p.y)); }\n", "");
    {
        std::string vs = "#version 120\nattribute vec4 p;\nvarying vec4 g;\nvoid main() { vec4 a = p;\n";
        for (int i = 0; i < (tegra() ? 300 : 600); ++i) vs += "  a = a * a.yzwx + p.wzyx;\n";
        vs += "  g = a; gl_Position = p; }\n";
        refuse("too long", vs, "instruction memory");
    }
    {
        std::string vs = "#version 120\nattribute vec4 p;\nvarying vec4 g;\nvoid main() {\n";
        for (int i = 0; i < 40; ++i) vs += "  vec4 a" + std::to_string(i) + " = p * " + std::to_string(i + 2) + ".5 + p.yzwx;\n";
        vs += "  vec4 s = vec4(0.0);\n";
        for (int i = 0; i < 40; ++i) vs += "  s = s * a" + std::to_string(i) + ".wzyx + a" + std::to_string(39 - i) + ";\n";
        vs += "  g = s; gl_Position = p; }\n";
        refuse("out of temps", vs, "temporaries");
    }
    refuse("relative constants beyond the memory",
           std::string("#version 120\nuniform vec4 c[") + (tgt->consts > 300 ? "500" : "300") + "];\nattribute vec4 p;\n"
           "void main() { gl_Position = c[int(p.x)]; }\n", "constant memory");
    if (tgt == &vp::kNv40)
        diff({"relative constants beyond 256", "#version 120\nuniform vec4 c[400];\nattribute vec4 p;\n"
              "void main() { gl_Position = c[int(abs(p.x) * 190.0)] + c[399]; }\n"});
}
