// glsl_test's GLSL 1.30 / 1.40 case programs through a backend test's differential runner
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
// Include after diff_run(name, module, gen, trials, opts, cbufs), RunOpts and gen_default; call glsl_cases::run().
#pragma once

#include "core/shader/glsl.h"
#include <array>
#include <map>
#include <functional>
#include <string>

namespace glsl_cases {
using namespace gpu::shader;
using namespace gpu::shader::glsl;

inline int programs, mismatches, unlinked;
inline bool native_offsets; // Options::tex_offsets for every compile
#define GLSL_CASES_OP_NAME(n, ...) #n,
inline const char* const kOpNames[] = {GPU_SHADER_OPS(GLSL_CASES_OP_NAME)};
inline const char kTargetList[] = GPU_SHADER_XSTR(GPU_SHADER_TEX_TARGETS);
inline std::string target_name(TexTarget t) { // n-th name of the target list
    std::string l(kTargetList), r;
    size_t at = 0;
    for (size_t i = 0; i < size_t(t); ++i) at = l.find(',', at) + 1;
    for (size_t e = at; e < l.size() && l[e] != ','; ++e)
        if (l[e] != ' ') r += l[e];
    return r;
}
inline std::map<std::string, int> coverage;
inline const char* L(const gpu::Vec<char>& v) { return v.size() ? v.data() : ""; }
inline uint32_t fb(float f) { uint32_t u; std::memcpy(&u, &f, 4); return u; }
inline const char* kDefVs = "void main() { gl_Position = ftransform(); }\n";
inline const char* kPassVs = "varying vec4 v;\nvoid main() { gl_Position = vec4(0.0); v = vec4(0.0); }\n";

inline std::string label(const std::string& src) {
    std::string n;
    for (char c : src.substr(src.find('\n') == std::string::npos ? 0 : src.find('\n') + 1, 48)) n += std::isalnum(uint8_t(c)) ? c : '_';
    return n;
}

// Both stages through the backend: the default uniform buffer (binding 0) holds cb[stage]
inline void run_program(const std::string& name, const Program& p, const std::vector<uint32_t>* cb, bool exact = false) {
    ++programs;
    for (int s = 0; s < 2; ++s) {
        const Module& m = s ? p.fs : p.vs;
        for (const Inst& in : m.code) {
            const bool tex = in.op == Op::kTex || in.op == Op::kTxb || in.op == Op::kTxl || in.op == Op::kTxd || in.op == Op::kTxp ||
                             in.op == Op::kTxf || in.op == Op::kTxs;
            ++coverage[std::string(kOpNames[size_t(in.op)]) + (tex ? std::string(" ") + target_name(in.target) : "")];
        }
        for (const auto& io : m.inputs) ++coverage["input sem " + std::to_string(int(io.sem)) + " interp " + std::to_string(int(io.interp))];
        std::vector<uint8_t> bufs[16];
        for (size_t b = 0; b < m.cbufs.size() && b < 16; ++b) {
            std::vector<uint32_t> w = cb[s];
            if (m.cbufs[b].binding != 0) { // uniform blocks: distinct float values with small integers in the low bits
                w.resize(size_t{m.cbufs[b].vec4s} * 4);
                for (size_t i = 0; i < w.size(); ++i) w[i] = fb(0.37f * float(i) - 1.1f + float(m.cbufs[b].binding));
            }
            bufs[b].resize(w.size() * 4);
            if (w.size()) std::memcpy(bufs[b].data(), w.data(), bufs[b].size());
        }
        RunOpts o;
        o.quiet = true, o.exact = exact;
        if (!diff_run((name + (s ? "_fs" : "_vs")).c_str(), m, gen_default, 4, o, bufs)) ++mismatches;
    }
}

inline bool compile_str(Stage st, const std::string& src, Shader& sh) {
    Options o;
    o.max_version = 130, o.texture_lod = true;
    return compile(st, src.data(), src.size(), o, sh);
}

// Accepted single shaders run with a minimal partner of the same version
inline bool compile_nv(Stage st, const char* src, size_t len, const Options& opt, Shader& sh) {
    Options o = opt;
    o.tex_offsets = native_offsets;
    if (!compile(st, src, len, o, sh)) return false;
    const bool glsl13 = std::strstr(src, "#version 130") || std::strstr(src, "#version 140");
    const char* other = st == Stage::kVertex ? (glsl13 ? "#version 130\nout vec4 c;\nvoid main() { c = vec4(1.0); }" : "void main() { gl_FragColor = vec4(1.0); }")
                                             : (glsl13 ? "#version 130\nin vec4 p;\nvoid main() { gl_Position = p; }" : kDefVs);
    Shader os;
    Program p;
    const Stage ost = st == Stage::kVertex ? Stage::kFragment : Stage::kVertex;
    if (!compile(ost, other, std::strlen(other), o, os) || !(st == Stage::kVertex ? link(sh, os, nullptr, 0, p) : link(os, sh, nullptr, 0, p))) {
        ++unlinked;
        return true;
    }
    std::vector<uint32_t> cb[2];
    for (int s = 0; s < 2; ++s) cb[s].assign(p.defaults[s].data(), p.defaults[s].data() + p.defaults[s].size());
    run_program((native_offsets ? "glsl_no_" : "glsl_") + label(std::string(src, len)), p, cb);
    return true;
}

struct Run {
    Program p;
    std::vector<uint32_t> cbuf[2];
    std::array<float, 4> color{}, frag_data[8]{};
    std::string name;
    bool ok = false;
    bool build(const std::string& vs, const std::string& fs, Options o = {}) {
        o.tex_offsets = native_offsets;
        Shader a, b;
        if (!compile(Stage::kVertex, vs.data(), vs.size(), o, a) || !compile(Stage::kFragment, fs.data(), fs.size(), o, b)) return false;
        AttribBinding binds[] = {{"pos", 0}, {"extra", 7}};
        if (!link(a, b, binds, 2, p)) return false;
        for (int s = 0; s < 2; ++s) cbuf[s].assign(p.defaults[s].data(), p.defaults[s].data() + p.defaults[s].size());
        name = std::string(native_offsets ? "glsl_no_" : "glsl_") + label(fs);
        sampler_lod(0.0f, -1000.0f, 1000.0f);
        return ok = true;
    }
    void sampler_lod(float bias, float lo, float hi) {
        const float v[4] = {bias, lo, hi, 0.0f};
        for (int s = 0; s < 2; ++s)
            for (uint32_t i = 0; p.sampler_lod[s] != kNoSlot && i < p.samplers.size() * 4u; ++i) cbuf[s][p.sampler_lod[s] * 4u + i] = fb(v[i & 3]);
    }
    bool set(const char* nm, std::initializer_list<float> v, uint32_t elem0 = 0) {
        uint32_t u, e;
        if (!find_uniform(p, nm, strlen(nm), u, e)) return false;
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
    bool exec(std::array<float, 4> = {0, 0, 0, 1}, bool = true) {
        run_program(name, p, cbuf);
        return true;
    }
};
struct RtCase {
    const char* name;
    const char* vs;
    const char* fs;
    std::array<float, 4> expect;
    float tol;
    std::function<void(Run&)> setup;
};
inline bool near4(const std::array<float, 4>&, std::array<float, 4>, float) { return true; }

// The frontend expectations are glsl_test's; here only the backend runs count
#pragma push_macro("CHECK")
#undef CHECK
#define CHECK(c, ...) ((void)sizeof(c))
#define compile compile_nv
#include "glsl130_cases.inc"
#include "glsl140_cases.inc"
#undef compile
#pragma pop_macro("CHECK")
#include "nv130_cases.inc"

inline void run() {
    for (bool n : {false, true}) { // texel offsets as coordinate shifts, then in the instructions
        native_offsets = n;
        run_130();
        run_140();
        run_backend_cases();
    }
    if (getenv("GLSL_CASES_COVERAGE"))
        for (const auto& [k, n] : coverage) std::printf("    %5d %s\n", n, k.c_str());
    std::printf("  glsl 1.30 / 1.40 cases: %d programs, %d stage mismatches, %d single shaders without a partner\n", programs,
                mismatches, unlinked);
}

} // namespace glsl_cases
