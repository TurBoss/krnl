// What doubles cost in programs of the intel-xe compiler: instructions, spilled values and time, for both kinds of lowering
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "core/shader/glsl.h"
#include "core/shader/ir.h"
#include "drivers/intel-xe/eu/cg_int.h"
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

namespace eu = fb::xe::eu;
namespace ir = gpu::shader;
namespace sl = gpu::shader::glsl;
using Clock = std::chrono::steady_clock;

static double ms_since(Clock::time_point t) { return std::chrono::duration<double, std::milli>(Clock::now() - t).count(); }

#define LOG2 "int e = (floatBitsToInt(f.x) - 0x3f3504f3) >> 23; float t = intBitsToFloat(floatBitsToInt(f.x) - (e << 23)) - 1.0, p = 7.0376836292e-2;" \
    "p = fma(p, t, -1.1514610310e-1); p = fma(p, t, 1.1676998740e-1); p = fma(p, t, -1.2420140846e-1); p = fma(p, t, 1.4249322787e-1);" \
    "p = fma(p, t, -1.6668057665e-1); p = fma(p, t, 2.0000714765e-1); p = fma(p, t, -2.4999993993e-1); p = fma(p, t, 3.3333331174e-1);" \
    "float z = t * t, y = fma(p * t, z, -0.5 * z); c.x = fma(t, 0.44269504088896, fma(y, 1.44269504088896, t)) + float(e);"
struct Case { const char* name; const char* decl; const char* body; };
static const Case kCases[] = {
    {"rsq", "flat in vec4 f;", "c.x = inversesqrt(f.x);"},
    {"rsq newton", "flat in vec4 f;", "float y = inversesqrt(f.x), h = f.x * y; c.x = fma(0.5 * y, fma(-h, y, 1.0), y);"},
    {"rsq guarded", "flat in vec4 f;", "float y = inversesqrt(f.x), h = f.x * y, r = fma(0.5 * y, fma(-h, y, 1.0), y); c.x = y * f.x > 0.0 && f.x <= 3.4e38 ? r : y;"},
    {"log2", "flat in vec4 f;", "c.x = log2(f.x);"},
    {"log2 exact", "flat in vec4 f;", LOG2},
    {"float only", "flat in vec4 f;", "c = f * u.xyzw + f.yzwx;"},
    {"add", "flat in dvec2 a, b;", "c = vec4(a + b, 0, 1);"},
    {"mul", "flat in dvec2 a, b;", "c = vec4(a * b, 0, 1);"},
    {"div", "flat in dvec2 a, b;", "c = vec4(a / b, 0, 1);"},
    {"one div", "flat in dvec2 a, b;", "c = vec4(a.x / b.y, 0, 0, 1);"},
    {"sqrt", "flat in dvec2 a, b;", "c = vec4(sqrt(a), 0, 1);"},
    {"inversesqrt", "flat in dvec2 a, b;", "c = vec4(inversesqrt(a), 0, 1);"},
    {"sqrt loop", "flat in dvec2 a, b;", "dvec2 s = a; for (int i = 0; i < n; ++i) s = sqrt(s * s + b); c = vec4(s, 0, 1);"},
    {"mat4 * vec4", "flat in dvec4 a;", "c = vec4(m * a);"},
    {"mat4 * mat4", "flat in dvec4 a;", "c = vec4((m * m2) * a);"},
    {"inverse(mat4)", "flat in dvec4 a;", "c = vec4(inverse(m) * a);"},
    {"inverse(mat3)", "flat in dvec4 a;", "c = vec4(inverse(dmat3(m)) * a.xyz, 1);"},
    {"8 mat4 * vec4", "flat in dvec4 a;", "dvec4 v = a; v = m * v; v = m2 * v; v = m * v; v = m2 * v; v = m * v; v = m2 * v; v = m * v; v = m2 * v; c = vec4(v);"},
    {"2 mat4 * vec4", "flat in dvec4 a;", "dvec4 v = a; v = m * v; v = m2 * v; c = vec4(v);"},
    {"mandelbrot", "flat in dvec2 a, b;", "dvec2 z = dvec2(0); int i = 0; for (; i < n; ++i) { z = dvec2(z.x * z.x - z.y * z.y, 2.0lf * z.x * z.y) + a; if (dot(z, z) > 4.0lf) break; } c = vec4(i);"},
};

int main(int argc, char** argv) {
    const int rounds = argc > 1 ? std::atoi(argv[1]) : 3;
    std::printf("%-14s %-7s %7s %8s | %28s | %28s\n", "", "", "IR", "low ms", "SIMD8 insts spill scr ms", "SIMD16 (no spilling)");
    int bad = 0;
    for (const Case& k : kCases) {
        sl::Options o;
        o.max_version = 450, o.fp64 = o.double_fma = true;
        o.double_fma = false;
        const std::string fs = std::string("#version 450\nlayout(std140) uniform B { dmat4 m, m2; vec4 u; int n; };\nout vec4 c;\n") + k.decl + "\nvoid main() { " + k.body + " }\n";
        std::string vs = "#version 450\nin vec4 p;\n";
        std::string d = k.decl;
        d.replace(d.find(" in "), 4, " out ");
        vs += d + "\nvoid main() { gl_Position = p; " + (d.find("vec4 f") != std::string::npos ? "f = p;" : d.find("dvec4 a") != std::string::npos ? "a = dvec4(p);" : "a = p.xy; b = p.zw;") + " }\n";
        sl::Shader a, b;
        sl::Program p;
        if (!sl::compile(ir::Stage::kVertex, vs.data(), vs.size(), o, a) || !sl::compile(ir::Stage::kFragment, fs.data(), fs.size(), o, b) || !sl::link(a, b, nullptr, 0, p)) {
            std::printf("%s: does not compile: %s %s %s\n", k.name, std::string(a.log.data(), a.log.size()).c_str(), std::string(b.log.data(), b.log.size()).c_str(), std::string(p.log.data(), p.log.size()).c_str()), ++bad;
            continue;
        }
        for (const int how : {0, 1, 2, 3}) {
            const bool turn = how & 1;
            ir::Module l;
            double low = 0;
            size_t n = 0;
            for (int r = 0; r < rounds; ++r) {
                l = ir::Module{};
                const auto t = Clock::now();
                (void)(ir::lower_doubles(p.fs, 0, l, turn) && (how > 1 || ir::compact_temps(l)));
                low += ms_since(t), n = l.code.size();
            }
            std::printf("%-14s %-7s %7zu %8.2f", k.name, how == 0 ? "" : how == 1 ? "in turn" : how == 2 ? "loose" : "turn l.", n, low / rounds);
            for (const uint32_t simd : {8u, 16u}) {
                eu::Program q;
                const char* e = nullptr;
                double ms = 0;
                for (int r = 0; r < rounds; ++r) {
                    eu::Program x;
                    const auto t = Clock::now();
                    e = eu::cg::compile_width(l, {}, simd, x, nullptr, simd == 8);
                    ms += ms_since(t);
                    if (!e) q = static_cast<eu::Program&&>(x);
                }
                std::printf(" | %6u %5u %6u %7.1f%s", q.insts, q.spilled, q.scratch, ms / rounds, e ? " no" : "   ");
            }
            std::printf("\n");
            if (!ir::double_ops(p.fs)) break;
        }
    }
    return bad;
}
