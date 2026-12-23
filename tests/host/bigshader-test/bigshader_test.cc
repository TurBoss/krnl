// Large shader programs must compile for the GPU: generated GLSL through the nv-tesla and nv-fermi backends
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "core/shader/glsl.h"
#include "drivers/nv-fermi/cg/sm20_cg.h"
#include "drivers/nv-tesla/cg/g80_cg.h"
#include "drivers/nv-common/units.h"

#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace S = gpu::shader;

namespace {

int g_fail = 0, g_pass = 0;
const char* g_envydis = nullptr; // envytools envydis: no unknown encodings allowed

struct Case {
    std::string name, vs, fs;
    uint8_t unit_shift = 0; // FS sampler units moved up by this (GL units up to 31)
    bool fermi = true;      // l[] beyond kSm20LocalMax (Mesa's TLS limit) is G80 only
    uint32_t fp_local = 0;  // exact FP l[] bytes required when set
};

std::string fmt(const char* f, ...) __attribute__((format(printf, 1, 2)));
std::string fmt(const char* f, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, f);
    vsnprintf(buf, sizeof(buf), f, ap);
    va_end(ap);
    return buf;
}

const char* kVsPass = "varying vec4 v;\nvoid main() { v = gl_Vertex; gl_Position = gl_Vertex; }\n";
const char* kFsPass = "varying vec4 v;\nvoid main() { gl_FragColor = v; }\n";

// Hundreds of values live at once: each depends on the input, all are summed in reverse order at the end
std::string live_values(unsigned n, bool frag) {
    std::string s = "varying vec4 v;\nvoid main() {\n";
    if (!frag) s += "    v = gl_Vertex;\n";
    for (unsigned i = 0; i < n; ++i)
        s += fmt("    vec4 t%u = %s * %u.0 + vec4(%u.25);\n", i, frag ? "v.wzyx" : "gl_Vertex.yzwx", i + 1, i);
    s += "    vec4 r = vec4(0.0);\n";
    for (unsigned i = n; i-- > 0;) s += fmt("    r = r * t%u + t%u.yzwx;\n", i, (i * 7) % n);
    s += frag ? "    gl_FragColor = r;\n}\n" : "    gl_Position = r;\n}\n";
    return s;
}

// A temp array of `vec4s` elements, written and read with dynamic indices
std::string temp_array(unsigned vec4s) {
    return fmt("varying vec4 v;\nuniform int k;\nvoid main() {\n    vec4 a[%u];\n"
               "    for (int i = 0; i < %u; ++i) a[i] = v * float(i);\n"
               "    int j = int(v.x * %u.0);\n    a[j] += vec4(1.0);\n"
               "    gl_FragColor = a[k] + a[%u - 1 - j];\n}\n",
               vec4s, vec4s, vec4s, vec4s);
}

// A loop nest the front end keeps as loops, with a long body
std::string loop_nest(unsigned depth, unsigned body) {
    std::string s = "varying vec4 v;\nuniform float u[8];\nvoid main() {\n    vec4 r = v;\n";
    for (unsigned d = 0; d < depth; ++d) s += fmt("%*sfor (int i%u = 0; i%u < 4; ++i%u) {\n", 4 * (d + 1), "", d, d, d);
    for (unsigned b = 0; b < body; ++b)
        s += fmt("%*sr = r.yzwx * u[%u] + vec4(float(i%u));\n", 4 * (depth + 1), "", b % 8, b % depth);
    for (unsigned d = depth; d-- > 0;) s += fmt("%*s}\n", 4 * (d + 1), "");
    s += "    gl_FragColor = r;\n}\n";
    return s;
}

// A straight-line program of `n` dependent vector operations
std::string unrolled(unsigned n) {
    std::string s = "varying vec4 v;\nvoid main() {\n    vec4 r = v;\n";
    for (unsigned i = 0; i < n; ++i) s += fmt("    r = r.wxyz * %u.5 + vec4(%u.0, 1.0, 2.0, 3.0);\n", i % 7 + 1, i);
    s += "    gl_FragColor = r;\n}\n";
    return s;
}

// A uniform array of `vec4s` elements read with a dynamic index
std::string uniform_array(unsigned vec4s, bool frag) {
    if (frag)
        return fmt("varying vec4 v;\nuniform vec4 u[%u];\nvoid main() {\n    int j = int(v.x);\n"
                   "    gl_FragColor = u[j] + u[%u];\n}\n", vec4s, vec4s - 1);
    return fmt("uniform vec4 u[%u];\nvarying vec4 v;\nvoid main() {\n    int j = int(gl_Vertex.w);\n"
               "    v = u[j];\n    gl_Position = u[j + 1] + u[%u];\n}\n", vec4s, vec4s - 1);
}

// `n` texture results live at once, combined at the end
std::string tex_live(unsigned n, unsigned units) {
    std::string s;
    for (unsigned u = 0; u < units; ++u) s += fmt("uniform sampler2D s%u;\n", u);
    s += "varying vec4 v;\nvoid main() {\n";
    for (unsigned i = 0; i < n; ++i) s += fmt("    vec4 t%u = texture2D(s%u, v.xy * %u.0 + v.zw);\n", i, i % units, i + 1);
    s += "    vec4 r = vec4(0.0);\n";
    for (unsigned i = 0; i < n; ++i) s += fmt("    r = r * t%u + t%u;\n", i, (i * 5 + 3) % n);
    s += "    gl_FragColor = r;\n}\n";
    return s;
}

bool envydis_clean(const char* name, const char* model, const uint32_t* code, size_t words) {
    // model: envydis machine and variant arguments
    if (!g_envydis) return true;
    const std::string bin = std::string("objs/host/bin/bigshader_") + name + ".bin";
    FILE* f = fopen(bin.c_str(), "wb");
    if (!f) return false;
    fwrite(code, 4, words, f);
    fclose(f);
    const std::string cmd = std::string(g_envydis) + " " + model + " -n -i " + bin + " 2>&1";
    FILE* p = popen(cmd.c_str(), "r");
    if (!p) return false;
    char line[512];
    unsigned bad = 0;
    std::string first;
    while (fgets(line, sizeof(line), p))
        if (strstr(line, "???") || strstr(line, "OOPS") ||
            (strstr(line, "unknown") && !strstr(line, "unknown: 00000020]")) || (strstr(line, "unk") && !strstr(line, "unk39"))) {
            if (!bad++) first = line;
        }
    pclose(p);
    remove(bin.c_str());
    if (bad) printf("  %s %s: %u undecoded lines, first: %s", name, model, bad, first.c_str());
    return bad == 0;
}

void run(const Case& c) {
    S::glsl::Options opt;
    S::glsl::Shader vs, fs;
    S::glsl::Program prg;
    const bool ok = S::glsl::compile(S::Stage::kVertex, c.vs.data(), c.vs.size(), opt, vs) &&
                    S::glsl::compile(S::Stage::kFragment, c.fs.data(), c.fs.size(), opt, fs) &&
                    S::glsl::link(vs, fs, nullptr, 0, prg);
    if (!ok) {
        ++g_fail;
        printf("FAIL %s: GLSL: %s%s%s\n", c.name.c_str(), vs.log.size() ? vs.log.data() : "",
               fs.log.size() ? fs.log.data() : "", prg.log.size() ? prg.log.data() : "");
        return;
    }
    if (c.unit_shift) { // GL units above 15 reach the pipe as they are; the drivers map them onto free bindings
        for (auto& sp : prg.fs.samplers) sp.unit = static_cast<uint8_t>(sp.unit + c.unit_shift);
        for (auto& in : prg.fs.code)
            if (S::op_info(in.op).cls == S::OpClass::kTex) in.unit = static_cast<uint8_t>(in.unit + c.unit_shift);
    }
    for (const S::Module* m : {&prg.vs, &prg.fs}) {
        uint8_t map[32], src[fb::nv::kHwUnits];
        bool remap = false;
        if (!fb::nv::map_units(*m, map, src, remap)) {
            ++g_fail;
            printf("FAIL %s: more than 16 sampler units\n", c.name.c_str());
            continue;
        }
        const char* st = m == &prg.vs ? "vp" : "fp";
        fb::nvt::G80Options go;
        go.max_local_bytes = fb::nvt::kG80LocalMax;
        go.unit_map = remap ? map : nullptr;
        fb::nvt::G80Program gp;
        const char* err = nullptr;
        if (!fb::nvt::g80_compile(*m, go, gp, &err)) {
            ++g_fail;
            printf("FAIL %s %s nv-tesla: %s\n", c.name.c_str(), st, err ? err : "?");
        } else {
            ++g_pass;
            printf("  %-24s %s nv-tesla %7zu bytes %2u gprs %6u l[] bytes\n", c.name.c_str(), st, gp.code.size() * 4,
                   gp.alloc_temp, gp.local_bytes);
            if (c.fp_local && m == &prg.fs && gp.local_bytes != c.fp_local)
                ++g_fail, printf("FAIL %s nv-tesla: %u l[] bytes, expected %u\n", c.name.c_str(), gp.local_bytes, c.fp_local);
            if (!envydis_clean((c.name + "_" + st + "_g80").c_str(), m == &prg.vs ? "-m g80 -V g84 -O vp" : "-m g80 -V g84 -O fp", gp.code.data(), gp.code.size())) ++g_fail;
        }
        if (!c.fermi) continue;
        fb::nvf::Sm20Options fo;
        fo.max_local_bytes = fb::nvf::kSm20LocalMax;
        fo.unit_map = remap ? map : nullptr;
        fb::nvf::Sm20Program fp;
        err = nullptr;
        if (!fb::nvf::sm20_compile(*m, fo, fp, &err)) {
            ++g_fail;
            printf("FAIL %s %s nv-fermi: %s\n", c.name.c_str(), st, err ? err : "?");
        } else {
            ++g_pass;
            printf("  %-24s %s nv-fermi %7zu bytes %2u gprs %6u l[] bytes\n", c.name.c_str(), st, fp.code.size() * 4,
                   fp.gprs, fp.local_bytes);
            if (c.fp_local && m == &prg.fs && fp.local_bytes != c.fp_local)
                ++g_fail, printf("FAIL %s nv-fermi: %u l[] bytes, expected %u\n", c.name.c_str(), fp.local_bytes, c.fp_local);
            if (fp.code.size() > 20 &&
                !envydis_clean((c.name + "_" + st + "_gf100").c_str(), "-m gf100", fp.code.data() + 20, fp.code.size() - 20))
                ++g_fail;
        }
    }
}

} // namespace

int main(int argc, char** argv) {
    for (int i = 1; i < argc; ++i)
        if (!strcmp(argv[i], "-e") && i + 1 < argc) g_envydis = argv[++i];
    std::vector<Case> cases;
    for (unsigned n : {64u, 200u, 400u}) {
        cases.push_back({fmt("live%u_fs", n), kVsPass, live_values(n, true)});
        cases.push_back({fmt("live%u_vs", n), live_values(n, false), kFsPass});
    }
    for (unsigned kib : {4u, 16u, 32u, 64u}) { // the largest arrays leave room for the other temps
        Case c{fmt("temparray%uk", kib), kVsPass, temp_array(kib * 64 - (kib >= 32 ? 64 : 0))};
        c.fermi = kib * 1024 - 1024 <= fb::nvf::kSm20LocalMax;
        cases.push_back(c);
    }
    cases.push_back({"loopnest4", kVsPass, loop_nest(4, 64)});
    cases.push_back({"loopnest6", kVsPass, loop_nest(6, 16)});
    for (unsigned n : {2000u, 4000u, 20000u}) cases.push_back({fmt("unrolled%u", n), kVsPass, unrolled(n)});
    for (unsigned n : {256u, 1000u, 4000u}) {
        cases.push_back({fmt("uarray%u_fs", n), kVsPass, uniform_array(n, true)});
        cases.push_back({fmt("uarray%u_vs", n), uniform_array(n, false), kFsPass});
    }
    for (unsigned n : {16u, 48u, 96u}) cases.push_back({fmt("texlive%u", n), kVsPass, tex_live(n, 16)});
    // Scalar and vec2 arrays take 4 and 8 bytes per element in l[] (glsl-predication-on-large-array)
    for (const char* ty : {"int", "vec2"}) {
        Case c{fmt("%sarray2048", ty), kVsPass,
               fmt("uniform int k;\n%s map[2048];\nvoid main() {\n    for (int i = 0; i < 2048; ++i) map[i] = %s(i);\n"
                   "    gl_FragColor = vec4(float(map[k]%s));\n}\n", ty, ty, ty[0] == 'v' ? ".y" : "")};
        c.fp_local = ty[0] == 'v' ? 2048 * 8 : 2048 * 4;
        cases.push_back(c);
    }
    for (uint8_t shift : {8, 16}) {
        Case c{fmt("texunits_plus%u", shift), kVsPass, tex_live(16, 16)};
        c.unit_shift = shift;
        cases.push_back(c);
    }
    for (const Case& c : cases) run(c);
    printf("bigshader_test: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
