// Host test: GLSL compiler corpus (positive / negative / preprocessor), runtime semantics via an IR interpreter
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "core/shader/glsl.h"
#include "core/shader/interp.h"
#include "core/shader/glsl/internal.h"
#include <cmath>
#include <limits>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <string>
#include <vector>
#include <algorithm>
#include <functional>

using namespace gpu::shader;
using namespace gpu::shader::glsl;

static int fails, passes;
static std::string g_corpus = getenv("CORPUS") ? getenv("CORPUS") : "tests/host/glsl-test/corpus";
static bool verbose;
#define CHECK(c, ...)                                                                                                  \
    do {                                                                                                               \
        if (c) ++passes;                                                                                               \
        else {                                                                                                         \
            ++fails;                                                                                                   \
            printf("FAIL %s:%d: %s ", __FILE__, __LINE__, #c);                                                         \
            printf(__VA_ARGS__);                                                                                       \
            printf("\n");                                                                                              \
        }                                                                                                              \
    } while (0)

#include "binary_cases.inc"

static std::string read_file(const std::string& p) {
    std::string s;
    if (FILE* f = fopen(p.c_str(), "rb")) {
        char b[4096];
        size_t n;
        while ((n = fread(b, 1, sizeof b, f)) > 0) s.append(b, n);
        fclose(f);
    }
    return s;
}

static std::vector<std::string> list_dir(const std::string& d) {
    std::vector<std::string> v;
    if (DIR* dir = opendir(d.c_str())) {
        while (dirent* e = readdir(dir)) {
            std::string n = e->d_name;
            if (n.size() > 5 && (n.ends_with(".vert") || n.ends_with(".frag"))) v.push_back(n);
        }
        closedir(dir);
    }
    std::sort(v.begin(), v.end());
    return v;
}

static const char* L(const gpu::Vec<char>& v) { return v.size() ? v.data() : ""; }
static Stage stage_of(const std::string& n) { return n.ends_with(".vert") ? Stage::kVertex : Stage::kFragment; }
static bool is_es(const std::string& src) { return src.find("#version 100") != std::string::npos; }

static const char* kDefVs = "void main() { gl_Position = ftransform(); }\n";
static const char* kDefFs = "void main() { gl_FragColor = vec4(1.0); }\n";
static const char* kDefVsEs = "#version 100\nattribute vec4 p;\nvoid main() { gl_Position = p; }\n";
static const char* kDefFsEs = "#version 100\nprecision mediump float;\nvoid main() { gl_FragColor = vec4(1.0); }\n";

static bool compile_str(Stage st, const std::string& src, Shader& sh) {
    Options o;
    o.max_version = 130, o.texture_lod = true;
    return compile(st, src.data(), src.size(), o, sh);
}

static void dump_module(const char* title, const Module& m) {
    std::vector<char> buf(1 << 20);
    dump(m, buf.data(), buf.size());
    printf("---- %s (%zu insts, %u temps)\n%s", title, m.code.size(), m.temps, buf.data());
    for (size_t i = 0; i < m.imm.size() / 4; ++i) {
        float f[4];
        memcpy(f, &m.imm[i * 4], 16);
        printf("  imm[%zu] = %g %g %g %g (0x%x)\n", i, f[0], f[1], f[2], f[3], m.imm[i * 4]);
    }
}

static void dump_reflection(const Program& p) {
    printf("  uniforms (%u + %u vec4):\n", p.uniform_vec4s[0], p.uniform_vec4s[1]);
    for (const Uniform& u : p.uniforms)
        printf("    %-40s type=0x%04x n=%u off=%d/%d samp=%d%s%s\n", p.str(u.name), static_cast<unsigned>(u.type), u.array,
               u.offset[0] == kNoSlot ? -1 : static_cast<int>(u.offset[0]), u.offset[1] == kNoSlot ? -1 : static_cast<int>(u.offset[1]),
               u.sampler == kNoSlot ? -1 : static_cast<int>(u.sampler),
               u.builtin ? " builtin" : "", u.has_init ? " init" : "");
    for (const Attribute& a : p.attribs)
        printf("  attrib %-20s type=0x%04x loc=%u locs=%u%s\n", p.str(a.name), static_cast<unsigned>(a.type), a.location,
               a.locs, a.builtin ? " builtin" : "");
}

// ---- corpus ----

static int n_pos, n_neg, n_pp, n_link;

static bool exec_program(const Program& p);

static void run_positive(const std::string& dir, bool pp) {
    auto files = list_dir(dir);
    std::vector<std::string> linked;
    for (const std::string& f : files) {
        const std::string src = read_file(dir + "/" + f);
        Shader sh;
        const bool ok = compile_str(stage_of(f), src, sh);
        CHECK(ok, "%s/%s failed to compile:\n%s", dir.c_str(), f.c_str(), L(sh.log));
        ++(pp ? n_pp : n_pos);
        if (!ok) continue;
        if (verbose && sh.log.size() > 1) printf("  %s log: %s", f.c_str(), L(sh.log));
    }
    for (const std::string& f : files) {
        const std::string base = f.substr(0, f.size() - 5);
        if (std::find(linked.begin(), linked.end(), base) != linked.end()) continue;
        linked.push_back(base);
        const std::string vsn = dir + "/" + base + ".vert", fsn = dir + "/" + base + ".frag";
        std::string vsrc = read_file(vsn), fsrc = read_file(fsn);
        const bool es = is_es(vsrc) || is_es(fsrc);
        if (vsrc.empty()) vsrc = es ? kDefVsEs : kDefVs;
        if (fsrc.empty()) fsrc = es ? kDefFsEs : kDefFs;
        Shader vs, fs;
        if (!compile_str(Stage::kVertex, vsrc, vs) || !compile_str(Stage::kFragment, fsrc, fs)) continue;
        AttribBinding binds[] = {{"a_bound_pos", 0}, {"a_bound_tangent", 6}};
        Program p;
        const bool ok = link(vs, fs, binds, 2, p);
        ++n_link;
        CHECK(ok, "%s link failed:\n%s", base.c_str(), L(p.log));
        if (!ok) continue;
        const char* err = nullptr;
        CHECK(validate(p.vs, &err) && validate(p.fs, &err), "%s IR invalid: %s", base.c_str(), err);
        // Round trip the wire format as the client/server IPC would
        gpu::Vec<uint8_t> w;
        Module back;
        CHECK(serialize(p.vs, w) && deserialize(w.data(), w.size(), back, &err), "%s serialize: %s", base.c_str(), err);
        CHECK(exec_program(p), "%s does not execute", base.c_str());
        if (vsrc.find("// DUMP") != std::string::npos || fsrc.find("// DUMP") != std::string::npos || verbose) {
            printf("==== %s\n", base.c_str());
            dump_reflection(p);
            dump_module("vertex", p.vs);
            dump_module("fragment", p.fs);
        }
    }
}

static void run_negative(const std::string& dir) {
    for (const std::string& f : list_dir(dir)) {
        const std::string src = read_file(dir + "/" + f);
        std::string expect;
        if (size_t e = src.find("// EXPECT: "); e != std::string::npos) expect = src.substr(e + 11, src.find('\n', e) - e - 11);
        const bool linkfail = src.find("// LINKFAIL") != std::string::npos;
        ++n_neg;
        Shader sh;
        const bool ok = compile_str(stage_of(f), src, sh);
        std::string log = L(sh.log);
        if (linkfail) {
            CHECK(ok, "%s should compile (link failure test):\n%s", f.c_str(), log.c_str());
            if (!ok) continue;
            const std::string partner = read_file(dir + "/" + f.substr(0, f.size() - 5) + (stage_of(f) == Stage::kVertex ? ".frag.in" : ".vert.in"));
            const bool es = is_es(src);
            Shader other;
            const Stage ost = stage_of(f) == Stage::kVertex ? Stage::kFragment : Stage::kVertex;
            const std::string osrc = !partner.empty() ? partner : (ost == Stage::kVertex ? (es ? kDefVsEs : kDefVs) : (es ? kDefFsEs : kDefFs));
            CHECK(compile_str(ost, osrc, other), "%s partner failed: %s", f.c_str(), L(other.log));
            Program p;
            const bool lok = ost == Stage::kFragment ? link(sh, other, nullptr, 0, p) : link(other, sh, nullptr, 0, p);
            log = L(p.log);
            CHECK(!lok, "%s should fail to link", f.c_str());
        } else {
            CHECK(!ok, "%s should fail to compile", f.c_str());
        }
        CHECK(expect.empty() || log.find(expect) != std::string::npos, "%s: expected '%s' in log:\n%s", f.c_str(),
              expect.c_str(), log.c_str());
        if (verbose) printf("  %s: %s", f.c_str(), log.c_str());
    }
}

// ---- IR interpreter for runtime checks ----

static uint32_t fb(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static float bf(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }

struct Machine {
    const Module& m;
    std::vector<std::array<uint32_t, 4>> r, in, out;
    const std::vector<uint32_t>* cb = nullptr;
    bool killed = false;
    explicit Machine(const Module& mod) : m(mod), r(mod.temps), in(mod.inputs.size()), out(mod.outputs.size()) {}

    std::array<uint32_t, 4>* reg(File f, uint32_t idx, uint32_t rel, uint8_t rc, bool& zero) {
        int64_t i = idx;
        if (rel != kNoRel) i += static_cast<int32_t>(r[rel][rc]);
        zero = false;
        static std::array<uint32_t, 4> z;
        z = {0, 0, 0, 0};
        auto in_arr = [&](int64_t k) {
            for (const TempArray& a : m.arrays)
                if (idx >= a.first && idx < a.first + a.len) return k >= a.first && k < a.first + a.len;
            return true;
        };
        switch (f) {
        case File::kTemp: if (i < 0 || i >= (int64_t)r.size() || !in_arr(i)) { zero = true; return &z; } return &r[i];
        case File::kInput: return &in[i];
        case File::kOutput: return &out[i];
        case File::kConst: {
            static std::array<uint32_t, 4> c;
            if (i < 0 || (size_t)(i * 4 + 3) >= cb->size()) { zero = true; return &z; }
            c = {(*cb)[i * 4], (*cb)[i * 4 + 1], (*cb)[i * 4 + 2], (*cb)[i * 4 + 3]};
            return &c;
        }
        case File::kImm: {
            static std::array<uint32_t, 4> c;
            c = {m.imm[i * 4], m.imm[i * 4 + 1], m.imm[i * 4 + 2], m.imm[i * 4 + 3]};
            return &c;
        }
        default: zero = true; return &z;
        }
    }
    void fetch(const Inst& ins, const Src& s, uint32_t o[4]) {
        bool z;
        auto* p = reg(s.file, s.index, s.rel, s.rel_comp, z);
        const bool fl = op_info(ins.op).cls == OpClass::kF || op_info(ins.op).cls == OpClass::kTex;
        const bool dbl = double_sources(ins.op);
        for (int c = 0; c < 4; ++c) {
            uint32_t x = (*p)[swz_comp(dbl ? double_swizzle(s.swizzle) : s.swizzle, c)];
            if ((fl || (dbl && c % 2)) && s.abs) x &= 0x7fffffffu;
            if ((fl || (dbl && c % 2)) && s.neg) x ^= 0x80000000u;
            o[c] = x;
        }
    }
    bool run() {
        const size_t n = m.code.size();
        std::vector<size_t> match(n, 0), loop_start(n, 0);
        std::vector<size_t> st;
        for (size_t i = 0; i < n; ++i) {
            const Op op = m.code[i].op;
            if (op == Op::kIf || op == Op::kLoop) st.push_back(i);
            else if (op == Op::kElse) { match[st.back()] = i; st.back() = i; }
            else if (op == Op::kEndIf) { match[st.back()] = i; st.pop_back(); }
            else if (op == Op::kEndLoop) { match[st.back()] = i; loop_start[i] = st.back(); st.pop_back(); }
        }
        std::vector<size_t> loops;
        size_t steps = 0;
        for (size_t pc = 0; pc < n; ++pc) {
            if (++steps > 10000000) return false;
            const Inst& ins = m.code[pc];
            uint32_t s[3][4] = {};
            const OpInfo& oi = op_info(ins.op);
            for (int k = 0; k < oi.srcs; ++k)
                if (ins.src[k].file != File::kNone) fetch(ins, ins.src[k], s[k]);
            switch (ins.op) {
            case Op::kNop: continue;
            case Op::kIf: if (!s[0][0]) pc = match[pc]; continue;
            case Op::kElse: pc = match[pc]; continue;
            case Op::kEndIf: continue;
            case Op::kLoop: loops.push_back(pc); continue;
            case Op::kEndLoop: pc = loop_start[pc]; continue;
            case Op::kBreak: pc = match[loops.back()]; loops.pop_back(); continue;
            case Op::kCont: pc = loops.back(); continue;
            case Op::kKill:
                if (ins.src[0].file == File::kNone || s[0][0]) { killed = true; return true; }
                continue;
            case Op::kRet: return true;
            default: break;
            }
            uint32_t res[4];
            if (ins.op == Op::kTxf) {
                // texel value: coordinates, lod in w
                res[0] = s[0][0], res[1] = s[0][1], res[2] = s[0][2], res[3] = s[1][0];
            } else if (ins.op == Op::kTxs) {
                // 64 x 32 x 5 (layers for 1D arrays in y), 7 levels
                const uint32_t l = s[0][0];
                res[0] = std::max(64u >> l, 1u), res[1] = ins.target == TexTarget::k1DArray ? 5 : std::max(32u >> l, 1u), res[2] = 5, res[3] = 7;
            } else if (oi.cls == OpClass::kTex) {
                // Deterministic fake texture: coordinates (divided for TXP), unit in w, lod/bias added to z
                float c[4];
                for (int k = 0; k < 4; ++k) memcpy(&c[k], &s[0][k], 4);
                if (ins.op == Op::kTxp) for (int k = 0; k < 3; ++k) c[k] /= c[3];
                float e = 0;
                if (ins.op == Op::kTxl || ins.op == Op::kTxb) memcpy(&e, &s[1][0], 4);
                if (ins.op == Op::kTxd) e = bf(s[1][0]) + 2 * bf(s[2][0]);
                float o[4] = {c[0], c[1], c[2] + e * 100.0f, static_cast<float>(ins.unit)};
                if (ins.target == TexTarget::kShadow2D || ins.target == TexTarget::kShadow1D) o[3] = 10.0f + ins.unit;
                for (int k = 0; k < 4; ++k) memcpy(&res[k], &o[k], 4);
            } else if (ins.op == Op::kDdx || ins.op == Op::kDdy) {
                res[0] = res[1] = res[2] = res[3] = 0;
            } else if (ins.op == Op::kVoteAny) { // a thread of one invocation
                res[0] = res[1] = res[2] = res[3] = s[0][0] ? ~0u : 0u;
            } else if (!eval_alu(ins, s, res)) {
                printf("interp: unsupported op %s\n", oi.name);
                return false;
            }
            bool z;
            auto* d = reg(ins.dst.file, ins.dst.index, ins.dst.rel, ins.dst.rel_comp, z);
            if (z) continue;
            const uint8_t mask = double_result(ins.op) ? double_words(ins.dst.mask) : ins.dst.mask;
            for (int c = 0; c < 4; ++c)
                if (mask & (1u << c)) (*d)[c] = res[c];
        }
        return true;
    }
};


struct Run {
    Program p;
    std::vector<uint32_t> cbuf[2];
    std::vector<std::array<float, 4>> attribs = std::vector<std::array<float, 4>>(16, {0, 0, 0, 1});
    std::array<float, 4> color{}, frag_data[8]{};
    float depth = 0;
    bool killed = false, ok = false;
    std::vector<std::array<uint32_t, 4>> vs_out;

    bool build(const std::string& vs, const std::string& fs, Options o = {}) {
        Shader a, b;
        if (!compile(Stage::kVertex, vs.data(), vs.size(), o, a)) { printf("VS compile:\n%s", L(a.log)); return false; }
        if (!compile(Stage::kFragment, fs.data(), fs.size(), o, b)) { printf("FS compile:\n%s", L(b.log)); return false; }
        AttribBinding binds[] = {{"pos", 0}, {"extra", 7}};
        if (!link(a, b, binds, 2, p)) { printf("link:\n%s", L(p.log)); return false; }
        for (int s = 0; s < 2; ++s) cbuf[s].assign(p.defaults[s].data(), p.defaults[s].data() + p.defaults[s].size());
        sampler_lod(0.0f, -1000.0f, 1000.0f);
        return ok = true;
    }
    // What libGL stores in Program::sampler_lod
    void sampler_lod(float bias, float lo, float hi) {
        const float v[4] = {bias, lo, hi, 0.0f};
        for (int s = 0; s < 2; ++s)
            for (uint32_t i = 0; p.sampler_lod[s] != kNoSlot && i < p.samplers.size() * 4u; ++i) cbuf[s][p.sampler_lod[s] * 4u + i] = fb(v[i & 3]);
    }
    bool set(const char* name, std::initializer_list<float> v, uint32_t elem0 = 0) {
        uint32_t u, e;
        if (!find_uniform(p, name, strlen(name), u, e)) { printf("no uniform %s\n", name); return false; }
        const Uniform& un = p.uniforms[u];
        e += elem0;
        size_t k = 0;
        const bool is_int = un.type == GlType::kInt || (un.type >= GlType::kIVec2 && un.type <= GlType::kIVec4) ||
                            (un.type >= GlType::kBool && un.type <= GlType::kBVec4);
        for (float x : v) {
            const uint32_t w = (e * un.cols + static_cast<uint32_t>(k / un.rows)) * 4 + k % un.rows;
            for (int s = 0; s < 2; ++s)
                if (un.offset[s] != kNoSlot) cbuf[s][un.offset[s] + w] = is_int ? static_cast<uint32_t>(static_cast<int32_t>(x)) : fb(x);
            ++k;
        }
        return true;
    }
    bool exec(std::array<float, 4> fragcoord = {0, 0, 0, 1}, bool front = true) {
        Machine v(p.vs);
        v.cb = &cbuf[0];
        for (size_t i = 0; i < p.vs.inputs.size(); ++i)
            for (int c = 0; c < 4; ++c) v.in[i][c] = p.vs.inputs[i].sem == Sem::kVertexId ? 5 : fb(attribs[p.vs.inputs[i].index][c]);
        if (!v.run()) return false;
        vs_out = v.out;
        Machine f(p.fs);
        f.cb = &cbuf[1];
        for (size_t i = 0; i < p.fs.inputs.size(); ++i) {
            const Io& io = p.fs.inputs[i];
            if (io.sem == Sem::kFragCoord) for (int c = 0; c < 4; ++c) f.in[i][c] = fb(fragcoord[c]);
            else if (io.sem == Sem::kFrontFace) f.in[i] = {front ? 0xffffffffu : 0u, 0, 0, 0};
            else
                for (size_t o = 0; o < p.vs.outputs.size(); ++o)
                    if (p.vs.outputs[o].sem == io.sem && p.vs.outputs[o].index == io.index) f.in[i] = v.out[o];
        }
        if (!f.run()) return false;
        killed = f.killed;
        for (size_t o = 0; o < p.fs.outputs.size(); ++o) {
            const Io& io = p.fs.outputs[o];
            if (io.sem == Sem::kColor) {
                std::array<float, 4> c;
                for (int k = 0; k < 4; ++k) c[k] = bf(f.out[o][k]);
                if (io.index == 0) color = c;
                frag_data[io.index] = c;
            }
            if (io.sem == Sem::kDepth) depth = bf(f.out[o][0]);
        }
        return true;
    }
    std::array<float, 4> vs_output(Sem s, uint8_t idx = 0) const {
        for (size_t o = 0; o < p.vs.outputs.size(); ++o)
            if (p.vs.outputs[o].sem == s && p.vs.outputs[o].index == idx)
                return {bf(vs_out[o][0]), bf(vs_out[o][1]), bf(vs_out[o][2]), bf(vs_out[o][3])};
        return {NAN, NAN, NAN, NAN};
    }
};

// Runs both stages once with default uniforms and fixed attributes; checks termination and op support
static bool exec_program(const Program& p) {
    std::vector<uint32_t> cv(p.defaults[0].data(), p.defaults[0].data() + p.defaults[0].size());
    std::vector<uint32_t> cf(p.defaults[1].data(), p.defaults[1].data() + p.defaults[1].size());
    Machine v(p.vs), f(p.fs);
    v.cb = &cv, f.cb = &cf;
    for (auto& in : v.in) in = {fb(0.5f), fb(0.25f), fb(0.125f), fb(1.0f)};
    if (!v.run()) return false;
    for (size_t i = 0; i < p.fs.inputs.size(); ++i)
        for (size_t o = 0; o < p.vs.outputs.size(); ++o)
            if (p.vs.outputs[o].sem == p.fs.inputs[i].sem && p.vs.outputs[o].index == p.fs.inputs[i].index) f.in[i] = v.out[o];
    return f.run();
}

static bool near4(const std::array<float, 4>& a, std::array<float, 4> b, float tol) {
    for (int i = 0; i < 4; ++i)
        if (!(std::fabs(a[i] - b[i]) <= tol * std::max(1.0f, std::fabs(b[i])))) return false;
    return true;
}

static const char* kPassVs = "varying vec4 v;\nvoid main() { gl_Position = vec4(0.0); v = vec4(0.0); }\n";

struct RtCase {
    const char* name;
    const char* vs; // nullptr: kPassVs
    const char* fs;
    std::array<float, 4> expect;
    float tol;
    std::function<void(Run&)> setup;
};

static void run_runtime();
static void run_130();
static void run_140();
static void run_gpu_shader4();
static void run_tess();
static void run_gs5();
static void run_subroutines();
static void run_glsl46();
static void run_es3();
static void run_es320();
static void run_prelude();
static void run_piglit_fixes();
static void run_pruning();
static void run_block_components();
static void run_units();
static void run_explicit_loc();
static void run_sample_shading();

// ---- constant folding accuracy ----

static void run_folding() {
    struct F {
        const char* expr;
        double expect;
        double tol;
    };
    const F cases[] = {
        {"sin(1.0)", std::sin(1.0), 1e-6}, {"cos(2.5)", std::cos(2.5), 1e-6}, {"tan(0.7)", std::tan(0.7), 1e-6},
        {"asin(0.3)", std::asin(0.3), 1e-6}, {"acos(-0.6)", std::acos(-0.6), 1e-6}, {"atan(2.0)", std::atan(2.0), 1e-6},
        {"atan(0.2)", std::atan(0.2), 1e-6}, {"atan(-1.0, -1.0)", std::atan2(-1.0, -1.0), 1e-6},
        {"atan(1.0, -3.0)", std::atan2(1.0, -3.0), 1e-6}, {"pow(2.0, 10.0)", 1024.0, 1e-6},
        {"pow(3.0, 0.5)", std::sqrt(3.0), 1e-6}, {"exp(1.5)", std::exp(1.5), 1e-6}, {"log(10.0)", std::log(10.0), 1e-6},
        {"exp2(-3.5)", std::exp2(-3.5), 1e-6}, {"log2(1000.0)", std::log2(1000.0), 1e-6},
        {"sqrt(2.0)", std::sqrt(2.0), 1e-7}, {"inversesqrt(4.0)", 0.5, 1e-7}, {"mod(7.5, 2.0)", 1.5, 1e-7},
        {"mod(-1.0, 3.0)", 2.0, 1e-6}, {"fract(-1.25)", 0.75, 1e-7}, {"floor(-1.5)", -2.0, 0},
        {"ceil(1.2)", 2.0, 0}, {"sign(-3.0)", -1.0, 0}, {"abs(-2.5)", 2.5, 0}, {"clamp(5.0, 0.0, 1.0)", 1.0, 0},
        {"mix(1.0, 3.0, 0.25)", 1.5, 1e-7}, {"step(0.5, 0.4)", 0.0, 0}, {"smoothstep(0.0, 1.0, 0.5)", 0.5, 1e-7},
        {"length(vec3(1.0, 2.0, 2.0))", 3.0, 1e-6}, {"distance(vec2(1.0), vec2(4.0, 5.0))", 5.0, 1e-6},
        {"dot(vec4(1.0, 2.0, 3.0, 4.0), vec4(4.0, 3.0, 2.0, 1.0))", 20.0, 0},
        {"cross(vec3(1.0, 0.0, 0.0), vec3(0.0, 1.0, 0.0)).z", 1.0, 0}, {"normalize(vec2(3.0, 4.0)).y", 0.8, 1e-6},
        {"reflect(vec2(1.0, -1.0), vec2(0.0, 1.0)).y", 1.0, 1e-7}, {"radians(180.0)", M_PI, 1e-6},
        {"degrees(1.0)", 180.0 / M_PI, 1e-5}, {"float(7 / 2)", 3.0, 0}, {"float(-7 / 2)", -3.0, 0}, {"float(5 / 0)", 0.0, 0},
        {"float(int(-2.7))", -2.0, 0}, {"float(ivec2(3.9, -3.9).y)", -3.0, 0}, {"(true ^^ false) ? 1.0 : 0.0", 1.0, 0},
        {"float(any(bvec3(false, true, false)))", 1.0, 0}, {"float(all(lessThan(vec2(1.0), vec2(2.0, 0.5))))", 0.0, 0},
        {"mat2(1.0, 2.0, 3.0, 4.0)[1][0]", 3.0, 0}, {"(mat2(1.0, 2.0, 3.0, 4.0) * vec2(1.0, 1.0)).y", 6.0, 0},
        {"(vec2(1.0, 1.0) * mat2(1.0, 2.0, 3.0, 4.0)).y", 7.0, 0}, {"transpose(mat3(2.0))[1][1]", 2.0, 0},
        {"outerProduct(vec2(1.0, 2.0), vec3(3.0, 4.0, 5.0))[2][1]", 10.0, 0},
        {"matrixCompMult(mat2(2.0), mat2(3.0))[0][0]", 6.0, 0}, {"vec4(1.0, 2.0, 3.0, 4.0).wzyx.y", 3.0, 0},
        {"float[3](1.0, 2.0, 3.0)[2]", 3.0, 0}, {"float(float[4](1.0, 2.0, 3.0, 4.0).length())", 4.0, 0},
        {"mat3(mat2(5.0))[2][2]", 1.0, 0}, {"mat2(mat3(1.0,2.0,3.0,4.0,5.0,6.0,7.0,8.0,9.0))[1][1]", 5.0, 0},
        {"faceforward(vec2(1.0), vec2(1.0), vec2(1.0)).x", -1.0, 0}, {"refract(vec2(0.0, -1.0), vec2(0.0, 1.0), 1.0).y", -1.0, 1e-6},
        {"(2 > 1 && 3 < 4) ? 2.0 : 0.0", 2.0, 0}, {"float(1 + 2 * 3 - 4)", 3.0, 0}, {"-vec2(1.0, 2.0).y", -2.0, 0},
        {"float(vec3(1.0) == vec3(1.0, 1.0, 1.0))", 1.0, 0}, {"float(bool(0.5))", 1.0, 0},
    };
    for (const F& c : cases) {
        std::string src = "#version 120\nconst float c = " + std::string(c.expr) + ";\nuniform float u = c;\nvoid main() { gl_FragColor = vec4(u); }\n";
        Shader fs, vs;
        Program p;
        const bool ok = compile_str(Stage::kFragment, src, fs) && compile_str(Stage::kVertex, kDefVs, vs) && link(vs, fs, nullptr, 0, p);
        CHECK(ok, "fold '%s' failed:\n%s%s", c.expr, L(fs.log), L(p.log));
        if (!ok) continue;
        size_t ui = 0;
        while (ui < p.uniforms.size() && strcmp(p.strings.data() + p.uniforms[ui].name, "u")) ++ui;
        CHECK(ui < p.uniforms.size(), "fold '%s': uniform u missing", c.expr);
        if (ui == p.uniforms.size()) continue;
        const float got = bf(p.defaults[1][p.uniforms[ui].offset[1]]);
        CHECK(std::fabs(got - c.expect) <= c.tol * std::max(1.0, std::fabs(c.expect)) + 1e-30, "fold '%s' = %.9g expected %.9g",
              c.expr, got, c.expect);
    }
}

#include "fp64.inc"
#include "fp64_glsl.inc"

int main(int argc, char** argv) {
    std::string& dir = g_corpus;
    if (argc == 4 && !strcmp(argv[1], "-d")) {
        // Debug: compile, link and dump a VS/FS pair
        Shader vs, fs;
        Program p;
        const bool ok = 2 == compile_str(Stage::kVertex, read_file(argv[2]), vs) + compile_str(Stage::kFragment, read_file(argv[3]), fs);
        printf("%s%s", L(vs.log), L(fs.log));
        if (!ok || !link(vs, fs, nullptr, 0, p)) {
            printf("%s", L(p.log));
            return 1;
        }
        dump_reflection(p);
        dump_module("vertex", p.vs);
        dump_module("fragment", p.fs);
        return 0;
    }
    if (argc >= 2 && !strcmp(argv[1], "-fuzz")) {
        // Robustness: every corpus file truncated at many offsets and with single-byte mutations must not crash
        const int step = argc > 2 ? atoi(argv[2]) : 3;
        size_t runs = 0;
        const char* subs[] = {"/pos", "/pp", "/neg"};
        const char repl[] = "(){}[];.,+-*/<>=!&|^?:#\n0x1e9aZ_ \\";
        for (const char* sub : subs)
            for (const std::string& f : list_dir(dir + sub)) {
                const std::string src = read_file(dir + sub + "/" + f);
                for (size_t n = 0; n < src.size(); n += step) {
                    Shader sh;
                    compile_str(stage_of(f), src.substr(0, n), sh);
                    std::string m = src;
                    m[n] = repl[(n * 7 + runs) % (sizeof(repl) - 1)];
                    Shader sm, other;
                    if (compile_str(stage_of(f), m, sm)) {
                        Program p;
                        const Stage ost = stage_of(f) == Stage::kVertex ? Stage::kFragment : Stage::kVertex;
                        if (compile_str(ost, ost == Stage::kVertex ? kDefVs : kDefFs, other))
                            ost == Stage::kFragment ? link(sm, other, nullptr, 0, p) : link(other, sm, nullptr, 0, p);
                        if (p.ok) {
                            const char* err = nullptr;
                            if (!validate(p.vs, &err) || !validate(p.fs, &err)) printf("FUZZ invalid IR %s @%zu: %s\n", f.c_str(), n, err);
                        }
                    }
                    runs += 2;
                }
            }
        printf("fuzz: %zu compiles survived\n", runs);
        return 0;
    }
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "-v")) verbose = true;
        else dir = argv[i];
    }
    run_positive(dir + "/pos", false);
    run_positive(dir + "/pp", true);
    run_negative(dir + "/neg");
    run_folding();
    run_fp64_opt(), run_fp64_nan(), run_fp64_literals(), run_fp64_exprs(), run_fp64_layouts(), run_fp64_memory(), run_fp64_link();
    run_runtime();
    run_units();
    run_130();
    run_140();
    run_gpu_shader4();
    run_tess();
    run_gs5();
    run_subroutines();
    run_glsl46();
    run_es3();
    run_es320();
    run_prelude();
    run_piglit_fixes();
    run_block_components();
    run_explicit_loc();
    run_sample_shading();
    run_pruning();
    run_binaries();
    printf("corpus: %d positive, %d preprocessor, %d negative shaders, %d programs linked\n", n_pos, n_pp, n_neg, n_link);
    printf("checks: %d passed, %d failed\n", passes, fails);
    printf(fails ? "GLSL TEST FAILED\n" : "GLSL TEST PASS\n");
    return fails != 0;
}

#include "runtime_cases.inc"
#include "units_cases.inc"
#include "glsl130_cases.inc"
#include "glsl140_cases.inc"
#include "gpu_shader4_cases.inc"
#include "tess_cases.inc"
#include "gs5_cases.inc"
#include "subroutine_cases.inc"
#include "glsl46_cases.inc"
#include "es3_cases.inc"
#include "es320_cases.inc"
#include "prelude_cases.inc"
#include "piglit_fix_cases.inc"
#include "prune_cases.inc"

// ---- GL_ARB_explicit_attrib_location ----

static bool compile_n(Stage st, std::initializer_list<const char*> srcs, Shader& sh) {
    std::vector<const char*> v(srcs);
    std::vector<size_t> n;
    for (const char* x : v) n.push_back(strlen(x));
    Options o;
    return compile_units(st, v.data(), n.data(), static_cast<uint32_t>(v.size()), o, sh);
}

static int attr_loc(const Program& p, const char* nm) { return find_attrib(p, nm, strlen(nm)); }

// Colour output index written by the fragment program (single output), or -1
static int color_index(const Program& p) {
    int r = -1;
    for (const Io& o : p.fs.outputs)
        if (o.sem == Sem::kColor) r = o.index;
    return r;
}

// GL_ARB_sample_shading: built-ins only with the extension, which the context has to offer
static void run_sample_shading() {
    namespace interp = gpu::shader::interp;
    const std::string ext = "#version 130\n#extension GL_ARB_sample_shading : require\n";
    const char* body = "out vec4 c;\nvoid main() { c = vec4(gl_SamplePosition, float(gl_SampleID), 1.0); gl_SampleMask[0] = gl_SampleID == 1 ? 5 : 2; }\n";
    auto build = [](const std::string& src, bool on, Shader& sh) {
        Options o;
        o.max_version = 130, o.sample_shading = on;
        return compile(Stage::kFragment, src.data(), src.size(), o, sh);
    };
    Shader a, b, fs, vs, w, n;
    CHECK(!build(ext + body, false, a), "sample shading the context does not offer");
    CHECK(!build(std::string("#version 130\n") + body, true, b), "sample shading without the extension");
    CHECK(!build(ext + "void main() { gl_SampleID = 1; }\n", true, w), "gl_SampleID is written");
    Program p, q;
    CHECK(build(ext + body, true, fs) && compile_str(Stage::kVertex, kDefVs, vs) && link(vs, fs, nullptr, 0, p), "sample shading: %s", L(fs.log));
    uint32_t id = ~0u, pos = ~0u, mask = ~0u, col = ~0u;
    for (uint32_t i = 0; i < p.fs.inputs.size(); ++i) (p.fs.inputs[i].sem == Sem::kSampleId ? id : pos) = i;
    for (uint32_t i = 0; i < p.fs.outputs.size(); ++i) (p.fs.outputs[i].sem == Sem::kSampleMask ? mask : col) = i;
    CHECK(id != ~0u && pos != ~0u && mask != ~0u && col != ~0u && p.fs.inputs.size() == 2 && p.fs.outputs.size() == 2, "sample shading i/o");
    CHECK(per_sample(p.fs) && p.fs.inputs[pos].sem == Sem::kSamplePos, "shaded per sample");
    if (mask == ~0u || col == ~0u || id == ~0u || pos == ~0u) return;
    interp::Program* ip = interp::create(p.fs);
    interp::Machine m;
    m.bind(ip);
    for (uint32_t l = 0; l < 4; ++l) m.in(id)->v[0][l] = l, m.in(pos)->v[0][l] = fb(0.25f * float(l)), m.in(pos)->v[1][l] = fb(0.5f);
    CHECK(m.run(0xf, true) == 0xf, "sample shading run");
    for (uint32_t l = 0; l < 4; ++l) {
        CHECK(m.out(mask)->v[0][l] == (l == 1 ? 5u : 2u), "gl_SampleMask lane %u", l);
        CHECK(bf(m.out(col)->v[0][l]) == 0.25f * float(l) && bf(m.out(col)->v[2][l]) == float(l), "sample built-ins lane %u", l);
    }
    interp::destroy(ip);
    CHECK(build("#version 130\nvoid main() { gl_FragColor = vec4(1.0); }\n", true, n) && compile_str(Stage::kVertex, kDefVs, vs) &&
              link(vs, n, nullptr, 0, q) && !per_sample(q.fs) && q.fs.outputs.size() == 1, "sample built-ins nobody uses");
}

static void run_explicit_loc() {
    const char* ext = "#extension GL_ARB_explicit_attrib_location : require\n";
    auto vs_src = [&](const char* decl, const char* body) { return std::string(ext) + decl + "void main() { " + body + " }\n"; };
    // Compile-time rules
    struct C {
        Stage st;
        const char* src;
        bool ok;
    };
    const C cases[] = {
        {Stage::kVertex, "layout(location = 3) in vec4 v;\nvoid main() { gl_Position = v; }\n", true},
        {Stage::kVertex, "#define L 0x2\nlayout(location = L) in vec4 v;\nvoid main() { gl_Position = v; }\n", true},
        {Stage::kVertex, "in vec4 v;\nout vec4 c;\nvoid main() { gl_Position = v; c = v; }\n", true},
        {Stage::kVertex, "layout(location = 1 + 1) in vec4 v;\nvoid main() { gl_Position = v; }\n", false},
        {Stage::kVertex, "layout(location = 1.0) in vec4 v;\nvoid main() { gl_Position = v; }\n", false},
        {Stage::kVertex, "layout(location = 0) attribute vec4 v;\nvoid main() { gl_Position = v; }\n", false},
        {Stage::kVertex, "in layout(location = 0) vec4 v;\nvoid main() { gl_Position = v; }\n", false},
        {Stage::kVertex, "layout(location = 0) out vec4 c;\nvoid main() { gl_Position = vec4(0.0); c = vec4(1.0); }\n", false},
        {Stage::kVertex, "layout(location = 0) in vec4 v[2];\nvoid main() { gl_Position = v[0]; }\n", false},
        {Stage::kVertex, "layout(position = 0) in vec4 v;\nvoid main() { gl_Position = v; }\n", false},
        {Stage::kVertex, "layout(location = 0, index = 0) in vec4 v;\nvoid main() { gl_Position = v; }\n", false},
        {Stage::kVertex, "void main() { in vec4 v; gl_Position = vec4(0.0); }\n", false},
        {Stage::kFragment, "layout(location = 1) out vec4 c;\nvoid main() { c = vec4(1.0); }\n", true},
        {Stage::kFragment, "layout(location = 0, index = 1) out vec4 c;\nvoid main() { c = vec4(1.0); }\n", true},
        {Stage::kFragment, "layout(location = 0, index = 2) out vec4 c;\nvoid main() { c = vec4(1.0); }\n", false},
        {Stage::kFragment, "layout(index = 0) out vec4 c;\nvoid main() { c = vec4(1.0); }\n", false},
        {Stage::kFragment, "layout(location = 0) in vec4 v;\nvoid main() { gl_FragColor = v; }\n", false},
        {Stage::kFragment, "layout(location = 0) varying vec4 v;\nvoid main() { gl_FragColor = v; }\n", false},
        {Stage::kFragment, "out mat2 c;\nvoid main() { c = mat2(1.0); }\n", false},
        {Stage::kFragment, "out vec4 c;\nvoid main() { c = vec4(1.0); gl_FragColor = vec4(0.0); }\n", false},
        {Stage::kFragment, "out vec4 c = vec4(1.0);\nvoid main() { }\n", false},
    };
    for (const C& c : cases) {
        Shader sh;
        const bool ok = compile_str(c.st, std::string(ext) + c.src, sh);
        CHECK(ok == c.ok, "explicit location compile %s: %s", c.ok ? "accepts" : "rejects", c.src);
    }
    {
        Shader sh; // without the extension 'layout' and global 'in' stay unknown
        CHECK(!compile_str(Stage::kVertex, "layout(location = 0) in vec4 v;\nvoid main() { gl_Position = v; }\n", sh), "layout needs the extension");
        Shader s2;
        CHECK(!compile_str(Stage::kVertex, "in vec4 v;\nvoid main() { gl_Position = v; }\n", s2), "global 'in' needs the extension");
        Shader s3;
        CHECK(compile_str(Stage::kVertex, "#ifdef GL_ARB_explicit_attrib_location\nvoid main() { gl_Position = vec4(0.0); }\n#endif\n", s3),
              "GL_ARB_explicit_attrib_location is predefined");
    }
    // Link: layout(location) over glBindAttribLocation over automatic locations; aliasing links
    {
        Shader vs, fs;
        Program p;
        AttribBinding binds[] = {{"a", 5}, {"b", 6}};
        const bool ok = compile_str(Stage::kVertex, vs_src("layout(location = 2) in vec4 a;\nin vec4 b;\nin vec4 c;\n", "gl_Position = a + b + c;"), vs) &&
                        compile_str(Stage::kFragment, kDefFs, fs) && link(vs, fs, binds, 2, p);
        CHECK(ok, "explicit + bound + automatic attributes link: %s", L(p.log));
        CHECK(attr_loc(p, "a") == 2 && attr_loc(p, "b") == 6 && attr_loc(p, "c") == 0, "attribute locations a %d b %d c %d",
              attr_loc(p, "a"), attr_loc(p, "b"), attr_loc(p, "c"));
    }
    {
        Shader vs, fs;
        Program p;
        const bool ok = compile_str(Stage::kVertex, vs_src("layout(location = 0) in mat4 m;\nlayout(location = 3) in vec4 q;\nuniform int x;\n",
                                                           "gl_Position = x == 0 ? m * vec4(1.0) : q;"), vs) &&
                        compile_str(Stage::kFragment, kDefFs, fs) && link(vs, fs, nullptr, 0, p);
        CHECK(ok && attr_loc(p, "m") == 0 && attr_loc(p, "q") == 3, "aliased matrix / vector attributes link: %s", L(p.log));
        int n3 = 0;
        for (const Io& i : p.vs.inputs) n3 += i.sem == Sem::kGeneric && i.index == 3;
        CHECK(n3 == 1, "aliased location 3 is one input (%d)", n3);
    }
    {
        Shader vs, fs;
        Program p;
        CHECK(compile_str(Stage::kVertex, vs_src("layout(location = 16) in vec4 v;\n", "gl_Position = v;"), vs) &&
                  compile_str(Stage::kFragment, kDefFs, fs) && !link(vs, fs, nullptr, 0, p),
              "attribute location beyond MAX_VERTEX_ATTRIBS fails to link");
    }
    {
        Shader a, b;
        CHECK(!compile_n(Stage::kVertex, {"#extension GL_ARB_explicit_attrib_location : require\nlayout(location = 0) in vec4 v;\nvec4 f();\nvoid main() { gl_Position = v + f(); }\n",
                                          "#extension GL_ARB_explicit_attrib_location : require\nlayout(location = 1) in vec4 v;\nvec4 f() { return v; }\n"}, a),
              "conflicting explicit locations across shaders of a stage fail");
        CHECK(compile_n(Stage::kVertex, {"attribute vec4 v;\nvoid main() { gl_Position = v; }\n",
                                         "#extension GL_ARB_explicit_attrib_location : require\nlayout(location = 4) in vec4 v;\nvec4 f() { return v; }\n"}, b),
              "a location from one shader of the stage applies: %s", L(b.log));
        Shader fs;
        Program p;
        CHECK(compile_str(Stage::kFragment, kDefFs, fs) && link(b, fs, nullptr, 0, p) && attr_loc(p, "v") == 4, "merged location %d",
              attr_loc(p, "v"));
    }
    // Fragment outputs: explicit and automatic locations, link errors of section 3.9.2
    struct F {
        const char* src;
        int index; // colour output written, -1: link fails
    };
    const F fcases[] = {
        {"layout(location = 2) out vec4 c;\nvoid main() { c = vec4(1.0); }\n", 2},
        {"out vec4 c;\nvoid main() { c = vec4(1.0); }\n", 0},
        {"layout(location = 0) out vec4 c;\nlayout(location = 0) out vec4 d;\nvoid main() { c = vec4(1.0); d = c; }\n", -1},
        {"layout(location = 0, index = 1) out vec4 c;\nvoid main() { c = vec4(1.0); }\n", -1},
        {"layout(location = 8) out vec4 c;\nvoid main() { c = vec4(1.0); }\n", -1},
        {"layout(location = 6) out vec4 c[3];\nvoid main() { c[0] = vec4(1.0); c[2] = c[0]; }\n", -1},
        {"layout(location = 0x7fffffff) out vec4 c;\nvoid main() { c = vec4(1.0); }\n", -1},
    };
    for (const F& f : fcases) {
        Shader vs, fs;
        Program p;
        const bool cok = compile_str(Stage::kVertex, kDefVs, vs) && compile_str(Stage::kFragment, std::string(ext) + f.src, fs);
        const bool ok = cok && link(vs, fs, nullptr, 0, p);
        CHECK(cok && ok == (f.index >= 0) && (!ok || color_index(p) == f.index), "fragment output %s: link %d index %d (%s%s)",
              f.src, ok, ok ? color_index(p) : -1, L(fs.log), L(p.log));
    }
    {
        Shader vs, fs;
        Program p;
        const bool ok = compile_str(Stage::kVertex, kDefVs, vs) &&
                        compile_str(Stage::kFragment, std::string(ext) + "layout(location = 1) out vec4 a;\nout vec4 b;\nout vec4 c;\n"
                                                                     "void main() { a = vec4(1.0); b = a; c = a; }\n", fs) &&
                        link(vs, fs, nullptr, 0, p);
        CHECK(ok && p.color_outputs == 0x7u, "automatic outputs fill around explicit ones: %x %s", p.color_outputs, L(p.log));
    }
    {
        // layout(location) wins over glBindFragDataLocation, which wins over automatic locations
        Shader vs, fs;
        Program p;
        AttribBinding frag[] = {{"a", 3}, {"b", 0}};
        const bool ok = compile_str(Stage::kVertex, kDefVs, vs) &&
                        compile_str(Stage::kFragment, std::string(ext) + "layout(location = 1) out vec4 a;\nout vec4 b;\nout vec4 c;\n"
                                                                     "void main() { a = vec4(1.0); b = a; c = a; }\n", fs) &&
                        link(vs, fs, nullptr, 0, p, frag, 2);
        uint32_t loc[3] = {9, 9, 9};
        for (const FragOutput& o : p.frag_outputs) loc[p.strings.data()[o.name] - 'a'] = o.location;
        CHECK(ok && loc[0] == 1 && loc[1] == 0 && loc[2] == 2, "explicit, bound and automatic outputs: %u %u %u %s", loc[0], loc[1], loc[2], L(p.log));
    }
    // GLSL 3.30 includes explicit locations and the bit conversions, and has the core profile by default
    const struct { const char* ver; Stage st; const char* src; bool ok; } v330[] = {
        {"#version 330\n", Stage::kVertex, "layout(location = 3) in vec4 p;\nvoid main() { gl_Position = p; }\n", true},
        {"#version 150\n", Stage::kVertex, "layout(location = 3) in vec4 p;\nvoid main() { gl_Position = p; }\n", false},
        {"#version 330\n", Stage::kFragment, "layout(location = 0, index = 1) out vec4 c;\nvoid main() { c = vec4(intBitsToFloat(floatBitsToInt(0.5))); }\n", true},
        {"#version 150\n", Stage::kFragment, "out vec4 c;\nvoid main() { c = vec4(intBitsToFloat(floatBitsToInt(0.5))); }\n", false},
        {"#version 330 core\n", Stage::kVertex, "void main() { gl_Position = gl_Vertex; }\n", false},
        {"#version 330\n", Stage::kVertex, "void main() { gl_Position = gl_Vertex; }\n", false},
        {"#version 330 compatibility\n", Stage::kVertex, "void main() { gl_Position = gl_Vertex; }\n", true},
        {"#version 330 es\n", Stage::kVertex, "void main() { gl_Position = vec4(0.0); }\n", false},
        {"#version 330\n#if __VERSION__ != 330 || !defined GL_core_profile\n#error\n#endif\n", Stage::kVertex, "void main() { gl_Position = vec4(0.0); }\n", true},
    };
    for (const auto& t : v330) {
        Options o;
        o.max_version = 330, o.max_dual_source_draw_buffers = 1;
        Shader sh;
        const std::string src = std::string(t.ver) + t.src;
        CHECK(compile(t.st, src.data(), src.size(), o, sh) == t.ok, "%s%s", src.c_str(), L(sh.log));
        o.max_version = 150;
        CHECK(src.find("330") == std::string::npos || !compile(t.st, src.data(), src.size(), o, sh), "3.30 needs the option: %s", src.c_str());
    }
    // inverse() comes with GLSL 1.40, determinant() with 1.50, square matrices only; constant arguments fold
    // (an array of size -1 fails the compile when the folded value is off)
    const struct { const char* src; bool ok; } mfn[] = {
        {"#version 140\nconst float d = inverse(mat2(2.0, 0.0, 1.0, 4.0))[1][0];\nfloat a[d == -0.125 ? 1 : -1];\nout vec4 c;\n"
         "void main() { c = vec4(a[0]); }\n", true},
        {"#version 150\nconst mat4 m = inverse(mat4(2.0, 0.0, 0.0, 0.0, 0.0, 4.0, 0.0, 0.0, 0.0, 0.0, 8.0, 0.0, 1.0, 2.0, 3.0, 1.0));\n"
         "float a[m[3][2] == -0.375 && m[2][2] == 0.125 ? 1 : -1];\nout vec4 c;\nvoid main() { c = vec4(a[0]); }\n", true},
        {"#version 150\nconst float d = determinant(mat3(2.0, 0.0, 0.0, 1.0, 3.0, 0.0, 5.0, 7.0, 4.0));\nfloat a[d == 24.0 ? 1 : -1];\n"
         "out vec4 c;\nvoid main() { c = vec4(a[0]); }\n", true},
        {"#version 150\nconst float d = determinant(mat4(0.0, 1.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 0.0, 3.0, 0.0, 0.0, 0.0, 0.0, 2.0));\n"
         "float a[d == -6.0 ? 1 : -1];\nout vec4 c;\nvoid main() { c = vec4(a[0]); }\n", true},
        {"#version 130\nuniform mat2 m;\nvoid main() { gl_FragColor = inverse(m)[0].xyxy; }\n", false},
        {"#version 140\nuniform mat2 m;\nout vec4 c;\nvoid main() { c = vec4(determinant(m)); }\n", false},
        {"#version 150\nuniform mat3x2 m;\nout vec4 c;\nvoid main() { c = vec4(determinant(m)); }\n", false},
        {"#version 150\nuniform mat2x4 m;\nout vec4 c;\nvoid main() { c = inverse(m)[0]; }\n", false},
    };
    for (const auto& t : mfn) {
        Options o;
        o.max_version = 150;
        Shader sh;
        CHECK(compile(Stage::kFragment, t.src, std::strlen(t.src), o, sh) == t.ok, "%s%s", t.src, L(sh.log));
    }
    // GL_ARB_shading_language_packing from GLSL 1.30: half rounding to nearest even, overflow, NaN, subnormals and
    // the norm encodings, all folded
    const struct { const char* src; bool ok; } pk[] = {
        {"#version 130\n#extension GL_ARB_shading_language_packing : require\n"
         "const bool ok = packHalf2x16(vec2(1.0, -2.0)) == 0xc0003c00u && packHalf2x16(vec2(65519.0, 65520.0)) == 0x7c007bffu &&\n"
         "  packHalf2x16(vec2(1.5 / 16777216.0, 2.5 / 16777216.0)) == 0x00020002u && packHalf2x16(vec2(1.0 + 1.0 / 2048.0, 0.0)) == 0x3c00u &&\n"
         "  unpackHalf2x16(0x8001fc00u) == vec2(-1.0 / 0.0, -1.0 / 16777216.0) && unpackHalf2x16(0x00003555u).x == 0.333251953125 &&\n"
         "  packUnorm2x16(vec2(0.5, 2.0)) == 0xffff8000u && packSnorm2x16(vec2(-1.0, 0.5)) == 0x40008001u &&\n"
         "  packUnorm4x8(vec4(0.0, 1.0, 0.5, -1.0)) == 0x0080ff00u && packSnorm4x8(vec4(-2.0, 1.0, 0.0, -0.5)) == 0xc0007f81u &&\n"
         "  unpackSnorm2x16(0x80000001u) == vec2(1.0 / 32767.0, -1.0) && unpackUnorm4x8(0xff000000u) == vec4(0.0, 0.0, 0.0, 1.0) &&\n"
         "  unpackSnorm4x8(0x0000817fu) == vec4(1.0, -1.0, 0.0, 0.0);\n"
         "float a[ok ? 1 : -1];\nvoid main() { gl_FragColor = vec4(a[0]); }\n", true},
        {"#version 130\n#extension GL_ARB_shading_language_packing : require\nconst float n = unpackHalf2x16(0x7e00u).x;\n"
         "float a[n != n ? 1 : -1];\nvoid main() { gl_FragColor = vec4(a[0]); }\n", true},
        {"#version 130\nvoid main() { gl_FragColor = vec4(float(packHalf2x16(vec2(1.0)))); }\n", false},
    };
    // GL_ARB_arrays_of_arrays
    const char* aoa = "#version 120\n#extension GL_ARB_arrays_of_arrays : enable\n";
    const struct { const char* src; bool ok; } ao[] = {
        {"const float c[2][2] = float[][2](float[2](1.0, 2.0), float[2](3.0, 4.0));\nfloat[3] a[2];\n"
         "float b[a.length() * 10 + a[1].length() == 23 && c[1][0] == 3.0 ? 1 : -1];\nvoid main() { gl_FragColor = vec4(b[0]); }\n", true},
        {"float a[2][];\nvoid main() { gl_FragColor = vec4(0.0); }\n", false},
        {"float[][2] a;\nvoid main() { a[2][1] = 1.0; gl_FragColor = vec4(a[1][0]); }\n", true},
        {"void main() { float a[2][2]; float b[3][2] = a; gl_FragColor = vec4(0.0); }\n", false},
        {"float f(float x[2][3]) { return x[1][2]; }\nvoid main() { float a[2][3]; gl_FragColor = vec4(f(a)); }\n", true},
        {"float f(float x[3][2]) { return x[1][1]; }\nvoid main() { float a[2][3]; gl_FragColor = vec4(f(a)); }\n", false},
    };
    for (const auto& t : ao) {
        Shader sh;
        const std::string src = std::string(aoa) + t.src;
        CHECK(compile(Stage::kFragment, src.data(), src.size(), Options{}, sh) == t.ok, "%s%s", src.c_str(), L(sh.log));
    }
    {
        Shader sh;
        const char* src = "#version 120\nfloat a[2][2];\nvoid main() { gl_FragColor = vec4(a[1][1]); }\n";
        CHECK(!compile(Stage::kFragment, src, strlen(src), Options{}, sh) && strstr(L(sh.log), "GL_ARB_arrays_of_arrays"),
              "arrays of arrays without the extension:\n%s", L(sh.log));
    }
    for (const auto& t : pk) {
        Options o;
        o.max_version = 130;
        Shader sh;
        const std::string src(t.src);
        CHECK(compile(Stage::kFragment, src.data(), src.size(), o, sh) == t.ok, "%s%s", t.src, L(sh.log));
    }
}
