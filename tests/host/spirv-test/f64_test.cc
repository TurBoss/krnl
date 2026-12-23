// Host test: Float64 of the SPIR-V frontend, GLSL compiled with glslang and glslc, run on the IR interpreter
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "core/shader/interp.h"
#include "core/shader/spirv.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

using namespace gpu::shader;
namespace {

int g_fail, g_checks, g_variant;
const char* g_test = "";
const char* kVariant[] = {"glslang", "glslc-O", "glslang-Os"};

void bad(const std::string& what) { printf("FAIL %s [%s]: %s\n", g_test, kVariant[g_variant], what.c_str()), ++g_fail; }

void check(const std::string& what, uint32_t lane, double got, double ref, double tol = 1e-14) {
    ++g_checks;
    if (std::isnan(ref) ? std::isnan(got) : std::isinf(ref) || tol == 0 ? got == ref : fabs(got - ref) <= tol * (fabs(ref) + 1e-300)) return;
    char t[160];
    snprintf(t, sizeof t, " lane %u: got %.17g, expected %.17g", lane, got, ref);
    bad(what + t);
}

bool compile(const std::string& src, const char* stage, std::vector<uint32_t>& out) {
    const bool text = src.compare(0, 2, "Op") == 0;
    const std::string in = std::string("objs/host/spirv-test/work/f64.") + stage, spv = "objs/host/spirv-test/work/f64.spv";
    FILE* f = fopen(in.c_str(), "w");
    if (!f) return false;
    fputs(src.c_str(), f), fclose(f), remove(spv.c_str());
    const std::string cmd = text ? "spirv-as --target-env vulkan1.0 -o " : g_variant == 1 ? "glslc --target-env=vulkan1.0 -O -o " : g_variant ? "glslangValidator -V --target-env vulkan1.0 -Os -o " : "glslangValidator -V --target-env vulkan1.0 -o ";
    if (system((cmd + spv + " " + in + " > objs/host/spirv-test/work/f64.log 2>&1").c_str())) return bad("glsl compile failed"), system("cat objs/host/spirv-test/work/f64.log"), false;
    f = fopen(spv.c_str(), "rb");
    uint32_t w;
    while (f && fread(&w, 4, 1, f) == 1) out.push_back(w);
    if (f) fclose(f);
    return f != nullptr;
}

using Buf = std::vector<uint8_t>;
struct Shader {
    Module m;
    SpirvReflection r;
    SpirvOptions opt;
    interp::Program* p = nullptr;
    interp::Machine mc;
    Buf sbuf[4], shared;
    std::vector<uint32_t> patch;
    ~Shader() { interp::destroy(p); }
    static void mem(void* u, const interp::MemReq& q) {
        Shader& s = *static_cast<Shader*>(u);
        const bool g = q.op == Op::kLdG || q.op == Op::kStG;
        uint32_t k = 0;
        for (const SbufBinding& b : s.r.sbufs)
            if (g && b.unit == q.unit) k = b.binding;
        Buf& b = g ? s.sbuf[k] : s.shared;
        for (uint32_t l = 0; l < 4; ++l)
            for (uint32_t c = 0; c < 4; ++c) {
                if (!(q.lanes & (1u << l)) || !(q.mask & (1u << c))) continue;
                const uint32_t at = q.src[0]->v[0][l] + 4 * c;
                if (at + 4 > b.size()) return bad("access out of range");
                if (q.op == Op::kLdG || q.op == Op::kLdS) memcpy(&q.dst->v[c][l], &b[at], 4);
                else memcpy(&b[at], &q.src[1]->v[c][l], 4);
            }
    }
    bool load(const std::string& src, const char* ext, Stage st, bool want = true) {
        std::vector<uint32_t> w;
        if (!compile((src.compare(0, 2, "Op") ? "#version 450\n" : "") + src, ext, w)) return false;
        opt.stage = st;
        SpirvError e;
        if (!spirv_to_ir(w.data(), w.size(), opt, m, &r, &e)) {
            if (want) bad(std::string("frontend: ") + e.msg + " word " + std::to_string(e.word) + " op " + std::to_string(e.opcode));
            return false;
        }
        p = interp::create(m);
        if (!p || !mc.bind(p)) return bad("interpreter setup"), false;
        mc.set_mem(mem, this);
        return true;
    }
    int find(const gpu::Vec<Io>& v, Sem s, uint32_t idx) {
        for (uint32_t i = 0; i < v.size(); ++i)
            if (v[i].sem == s && v[i].index == idx) return static_cast<int>(i);
        return -1;
    }
    void in(uint32_t loc, uint32_t lane, uint32_t word, double d, uint32_t vertex = 0) {
        const int i = find(m.inputs, Sem::kGeneric, loc);
        uint32_t u[2];
        memcpy(u, &d, 8);
        if (i >= 0) mc.in(i, vertex)->v[word][lane] = u[0], mc.in(i, vertex)->v[word + 1][lane] = u[1];
    }
    double out(uint32_t loc, uint32_t lane, uint32_t word) {
        const int i = find(m.outputs, Sem::kGeneric, loc);
        if (i < 0) return bad("no output " + std::to_string(loc)), 0;
        uint32_t u[2] = {mc.out(i)->v[word][lane], mc.out(i)->v[word + 1][lane]};
        double d;
        memcpy(&d, u, 8);
        return d;
    }
    void run() {
        for (uint32_t i = 0; i < m.inputs.size(); ++i)
            if (m.inputs[i].sem == Sem::kLocalIndex)
                for (uint32_t l = 0; l < 4; ++l) mc.in(i)->v[0][l] = l;
        if (mc.run(0xf, false) != 0xf) bad("lanes not completed");
    }
};

// ---- operations: each expression goes to its place of an output buffer ----
struct Args {
    double a[4], b[4], c[4];
    int32_t i[4];
    float f[4];
};
struct Case {
    const char* expr;
    std::function<double(const Args&)> ref;
    double tol = 1e-14;
};
double dot(const double* a, const double* b, int n) {
    double r = 0;
    for (int i = 0; i < n; ++i) r += a[i] * b[i];
    return r;
}
double det(const double* m, int n) { // any size, column major or not
    if (n == 1) return m[0];
    double r = 0;
    for (int k = 0; k < n; ++k) {
        double s[9];
        for (int i = 1; i < n; ++i)
            for (int j = 0, x = 0; j < n; ++j)
                if (j != k) s[(i - 1) * (n - 1) + x++] = m[i * n + j];
        r += (k & 1 ? -1 : 1) * m[k] * det(s, n - 1);
    }
    return r;
}
// A well-conditioned matrix from the arguments, as mat4() of the shader
void mat(const Args& v, double* m) {
    for (int c = 0; c < 4; ++c)
        for (int r = 0; r < 4; ++r) m[c * 4 + r] = v.a[r] * 0.1 * (c + 1) + (c == r ? 5 + v.b[c] : 0) + 0.01 * c * r * v.c[r];
}

const Case kCases[] = {
#define C(e, ...) {e, [](const Args& v) -> double { [[maybe_unused]] const double *a = v.a, *b = v.b, *c = v.c; __VA_ARGS__ }},
#define X(e, ...) {e, [](const Args& v) -> double { [[maybe_unused]] const double *a = v.a, *b = v.b, *c = v.c; __VA_ARGS__ }, 0.0},
#define B(e, ...) X("double(" e ")", return (__VA_ARGS__) ? 1 : 0;)
    X("a.x + b.x", return a[0] + b[0];) X("(a - b).w", return a[3] - b[3];) X("(a.xyz * b.zyx).z", return a[2] * b[0];)
    X("-a.y", return -a[1];) X("(-a).w", return -a[3];) C("a.x / b.x", return a[0] / b[0];) C("(a / b).w", return a[3] / b[3];)
    X("(a * b.y).w", return a[3] * b[1];) X("(2.5lf * a.zw).y", return 2.5 * a[3];)
    C("a.x * b.y + c.z", return a[0] * b[1] + c[2];) C("dot(a, b)", return dot(a, b, 4);) C("dot(a.xyz, b.xyz)", return dot(a, b, 3);)
    C("dot(a.zw, b.xy)", return a[2] * b[0] + a[3] * b[1];) C("mod(a.x, b.y)", return a[0] - b[1] * floor(a[0] / b[1]);)
    C("mod(a, 1.75lf).z", return a[2] - 1.75 * floor(a[2] / 1.75);)
    X("abs(a).z", return fabs(a[2]);) X("abs(-a.x)", return fabs(a[0]);) X("sign(a).y", return a[1] > 0 ? 1 : a[1] < 0 ? -1 : 0;)
    X("floor(a).x", return floor(a[0]);) X("ceil(a.xyz).z", return ceil(a[2]);) X("trunc(a).w", return trunc(a[3]);)
    X("roundEven(a).x", return nearbyint(a[0]);) X("fract(a.zw).x", return a[2] - floor(a[2]);)
    X("min(a, b).w", return fmin(a[3], b[3]);) X("max(a.xyz, 0.25lf).z", return fmax(a[2], 0.25);)
    X("clamp(a, -1.0lf, 1.5lf).x", return fmin(fmax(a[0], -1), 1.5);) X("clamp(a.yz, b.yz, b.yz + 1.0lf).y", return fmin(fmax(a[2], b[2]), b[2] + 1);)
    C("mix(a, b, 0.25lf).z", return a[2] + (b[2] - a[2]) * 0.25;) C("mix(a, b, c).w", return a[3] + (b[3] - a[3]) * c[3];)
    X("mix(a, b, greaterThan(c, dvec4(0.0))).z", return c[2] > 0 ? b[2] : a[2];) X("mix(a, b, greaterThan(c, dvec4(0.0))).y", return c[1] > 0 ? b[1] : a[1];)
    X("step(a, b).y", return b[1] < a[1] ? 0 : 1;) X("step(0.5lf, a.xyz).z", return a[2] < 0.5 ? 0 : 1;)
    C("smoothstep(-2.0lf, 3.0lf, a.zw).y", double t = fmin(fmax((a[3] + 2) / 5, 0), 1); return t * t * (3 - 2 * t);)
    C("sqrt(abs(a)).w", return sqrt(fabs(a[3]));) C("inversesqrt(abs(a.xy)).y", return 1 / sqrt(fabs(a[1]));)
    X("fma(a, b, c).z", return fma(a[2], b[2], c[2]);) C("length(a)", return sqrt(dot(a, a, 4));) C("length(a.xyz)", return sqrt(dot(a, a, 3));)
    X("length(a.x)", return fabs(a[0]);) C("distance(a.xy, b.xy)", return sqrt((a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]));)
    C("normalize(a.xyz).z", return a[2] / sqrt(dot(a, a, 3));) C("cross(a.xyz, b.xyz).x", return a[1] * b[2] - a[2] * b[1];)
    C("cross(a.xyz, b.xyz).y", return a[2] * b[0] - a[0] * b[2];) C("cross(a.xyz, b.xyz).z", return a[0] * b[1] - a[1] * b[0];)
    X("faceforward(a.xy, b.xy, c.xy).y", return b[0] * c[0] + b[1] * c[1] < 0 ? a[1] : -a[1];)
    C("reflect(a.xyz, b.xyz).z", return a[2] - 2 * dot(a, b, 3) * b[2];)
    C("refract(normalize(a.xyz), normalize(b.xyz), 0.66lf).y", double la = sqrt(dot(a, a, 3)), lb = sqrt(dot(b, b, 3)), d = dot(a, b, 3) / la / lb, k = 1 - 0.66 * 0.66 * (1 - d * d);
      return k < 0 ? 0 : 0.66 * a[1] / la - (0.66 * d + sqrt(k)) * b[1] / lb;)
    X("ldexp(a, i).x", return ldexp(a[0], v.i[0]);) X("ldexp(a, i).w", return ldexp(a[3], v.i[3]);) X("ldexp(a.x, 1100)", return ldexp(a[0], 1100);)
    X("ldexp(ldexp(a.y, -600), -300)", return ldexp(a[1], -900);)
    X("fr.x", int e; return frexp(a[0], &e);) X("fr.z", int e; return frexp(a[2], &e);) X("double(fe.x)", int e; frexp(a[0], &e); return e;) X("double(fe.z)", int e; frexp(a[2], &e); return e;)
    X("mf.x", double w; return modf(a[0], &w);) X("mf.w", double w; return modf(a[3], &w);) X("mw.w", double w; modf(a[3], &w); return w;)
    X("packDouble2x32(unpackDouble2x32(a.y))", return a[1];) X("packDouble2x32(uvec2(5u, 0x40000000u))", uint64_t u = 0x4000000000000005ull; double d; memcpy(&d, &u, 8); return d;)
    X("double(unpackDouble2x32(a.z).y)", uint64_t u; memcpy(&u, &a[2], 8); return double(uint32_t(u >> 32));)
    X("double(f.y)", return v.f[1];) X("dvec4(f).w", return v.f[3];) X("double(float(a.x))", return float(a[0]);) X("double(vec4(a).w)", return float(a[3]);)
    X("double(i.w)", return v.i[3];) X("double(uvec4(i).x)", return uint32_t(v.i[0]);) X("double(int(a.w))", return int(a[3]);) X("double(ivec4(a).y)", return int(a[1]);)
    X("double(uint(abs(a.w)))", return uint32_t(fabs(a[3]));) X("double(a.x > 0.0lf)", return a[0] > 0;)
    B("a.x < b.x", a[0] < b[0]) B("a.y > b.y", a[1] > b[1]) B("a.z <= b.z", a[2] <= b[2]) B("a.w >= b.w", a[3] >= b[3]) B("a.x == b.x", a[0] == b[0])
    B("a != b", a[0] != b[0] || a[1] != b[1] || a[2] != b[2] || a[3] != b[3]) B("a == a", true) B("all(lessThan(a, b + 10.0lf))", a[0] < b[0] + 10 && a[1] < b[1] + 10 && a[2] < b[2] + 10 && a[3] < b[3] + 10)
    B("lessThanEqual(a, b).w", a[3] <= b[3]) B("isnan(a.x - a.x)", false) B("isinf(b.x / (a.x - a.x))", true) B("isnan((a.x - a.x) / (b.x - b.x))", true)
    B("!((a.x - a.x) / (b.x - b.x) < a.y)", true) B("(a.x - a.x) / (b.x - b.x) != a.y", true)
    X("dvec4(a.w, b.yz, c.x).z", return b[2];) X("dvec3(a.zw, b.x).y", return a[3];) X("a.wzyx.x", return a[3];) X("vec2x.y", return b[3];) X("a[k & 3]", return a[v.i[1] & 3];)
    X("ins[k & 3]", return 7.5;) X("ins[(k + 1) & 3]", return v.a[(v.i[1] + 1) & 3];) X("arr[k & 3].z", return (v.i[1] & 3) == 2 ? 9 : b[2] + (v.i[1] & 3);) X("arr[2][k & 1]", return b[v.i[1] & 1] + 2;)
    X("pick(a.xyz, c.x > 0.0lf).z", return v.c[0] > 0 ? a[2] : -1;) X("loop", double r = 0; for (int n = 0; n < (v.i[1] & 3) + 1; ++n) r = r * 0.5 + a[n]; return r;)
    C("(M * a).x", double m[16]; mat(v, m); return m[0] * a[0] + m[4] * a[1] + m[8] * a[2] + m[12] * a[3];)
    C("(M * a).w", double m[16]; mat(v, m); return m[3] * a[0] + m[7] * a[1] + m[11] * a[2] + m[15] * a[3];)
    C("(a * M).z", double m[16]; mat(v, m); return dot(a, m + 8, 4);) C("(dmat3x4(M) * a.xyz).w", double m[16]; mat(v, m); return m[3] * a[0] + m[7] * a[1] + m[11] * a[2];)
    C("(M * M)[2].y", double m[16]; mat(v, m); return m[1] * m[8] + m[5] * m[9] + m[9] * m[10] + m[13] * m[11];) C("(M * 3.0lf)[3].w", double m[16]; mat(v, m); return m[15] * 3;)
    C("(dmat4x3(M) * dmat3x4(M))[2].z", double m[16]; mat(v, m); return m[2] * m[8] + m[6] * m[9] + m[10] * m[10] + m[14] * m[11];)
    C("transpose(M)[1].w", double m[16]; mat(v, m); return m[13];) C("transpose(dmat3x2(M))[1].z", double m[16]; mat(v, m); return m[9];)
    C("outerProduct(a.xyz, b.xy)[1].z", return a[2] * b[1];) C("matrixCompMult(M, M)[1].x", double m[16]; mat(v, m); return m[4] * m[4];) C("(M + M)[3].x", double m[16]; mat(v, m); return 2 * m[12];)
    {"determinant(M)", [](const Args& v) { double m[16]; mat(v, m); return det(m, 4); }, 1e-13},
    {"determinant(dmat3(M))", [](const Args& v) { double m[16], s[9]; mat(v, m); for (int i = 0; i < 9; ++i) s[i] = m[i / 3 * 4 + i % 3]; return det(s, 3); }, 1e-13},
    {"determinant(dmat2(M))", [](const Args& v) { double m[16]; mat(v, m); return m[0] * m[5] - m[4] * m[1]; }, 1e-13},
#define INV(n, i, j) {"(inverse(dmat" #n "(M)) * dmat" #n "(M))[" #i "][" #j "]", [](const Args&) -> double { return i == j; }, -1e-12},
    INV(4, 0, 0) INV(4, 0, 1) INV(4, 0, 2) INV(4, 0, 3) INV(4, 1, 0) INV(4, 1, 1) INV(4, 1, 2) INV(4, 1, 3) INV(4, 2, 0) INV(4, 2, 1) INV(4, 2, 2) INV(4, 2, 3)
    INV(4, 3, 0) INV(4, 3, 1) INV(4, 3, 2) INV(4, 3, 3) INV(3, 0, 0) INV(3, 0, 1) INV(3, 0, 2) INV(3, 1, 0) INV(3, 1, 1) INV(3, 1, 2) INV(3, 2, 0) INV(3, 2, 1) INV(3, 2, 2)
    INV(2, 0, 0) INV(2, 0, 1) INV(2, 1, 0) INV(2, 1, 1)
};

void test_ops() {
    g_test = "ops";
    const uint32_t n = sizeof kCases / sizeof *kCases;
    std::string s = R"(layout(local_size_x = 4) in;
struct Args { dvec4 a, b, c; ivec4 i; vec4 f; };
layout(std430, binding = 0) readonly buffer In { Args v[]; };
layout(std430, binding = 1) writeonly buffer Out { double o[]; };
dvec3 pick(dvec3 x, bool t) { if (t) return x; return dvec3(1.0, -2.0, -1.0); }
void main() {
    uint l = gl_LocalInvocationIndex, at = l * )" + std::to_string(n) + R"(;
    dvec4 a = v[l].a, b = v[l].b, c = v[l].c;
    ivec4 i = v[l].i;
    vec4 f = v[l].f;
    int k = i.y;
    dmat4 M;
    for (int x = 0; x < 4; ++x) M[x] = a * 0.1lf * double(x + 1) + 0.01lf * double(x) * dvec4(0, 1, 2, 3) * c;
    for (int x = 0; x < 4; ++x) M[x][x] += 5.0lf + b[x];
    ivec4 fe;
    dvec4 fr = frexp(a, fe), mw, mf = modf(a, mw), ins = a;
    ins[k & 3] = 7.5lf;
    dvec3 arr[4];
    for (int x = 0; x < 4; ++x) arr[x] = b.xyz + double(x);
    arr[2].z = 9.0lf;
    dvec2 vec2x = dvec2(0.0, 0.0);
    vec2x.yx = b.wx;
    double loop = 0.0lf;
    for (int x = 0; x < (k & 3) + 1; ++x) loop = loop * 0.5lf + a[x];
)";
    for (uint32_t k = 0; k < n; ++k) s += "    o[at + " + std::to_string(k) + "] = " + kCases[k].expr + ";\n";
    Args v[4] = {{{1.25, -2.75, 0.1, 3.7}, {0.7, 1.3, -0.2, 2.9}, {0.5, -0.25, 1.5, 0.125}, {3, 6, -5, 17}, {0.1f, 2.5f, -3.75f, 1e20f}},
                 {{-7.5, 0.3, 12.125, -1e9}, {1.5, 2.25, 3.0, 0.3}, {-0.5, 1.0, 0.3, 0.75}, {-20, 3, 12345, -2000000000}, {-1e-30f, 0.3f, 7.0f, 1.0f}},
                 {{1e100, 2.5, -0.5, 0.75}, {3.0, 2.5, 1.0 / 3, -0.9}, {1.0, 2.0, -3.0, 0.5}, {-1060, 1, 0, 1}, {1.0f, 2.0f, 3.0f, 4.0f}},
                 {{0.5, 1.5, 2.5, -3.5}, {0.25, 0.5, 2.5, -3.5}, {-1.0 / 7, 0.1, 0.2, -0.3}, {0, 4, 1, 2}, {16777216.0f, -0.0f, 0.5f, 1e-10f}}};
    v[2].a[0] = 1e5; // the matrices stay well-conditioned
    for (int fma_bit = 0; fma_bit < 2; ++fma_bit) {
        Shader sh;
        sh.opt.float64 = true, sh.opt.double_fma = fma_bit;
        if (!sh.load(s + "}\n", "comp", Stage::kCompute)) return;
        sh.sbuf[0].assign(reinterpret_cast<uint8_t*>(v), reinterpret_cast<uint8_t*>(v + 4));
        sh.sbuf[1].assign(4 * n * 8, 0xcc);
        sh.run();
        for (uint32_t l = 0; l < 4; ++l)
            for (uint32_t k = 0; k < n; ++k) {
                double got;
                memcpy(&got, &sh.sbuf[1][(l * n + k) * 8], 8);
                const double ref = kCases[k].ref(v[l]), tol = kCases[k].tol;
                if (!strncmp(kCases[k].expr, "fma", 3) && !fma_bit) check(kCases[k].expr, l, got, ref, 1e-14);
                else if (tol < 0) check(kCases[k].expr, l, got + 1, ref + 1, l == 1 || l == 2 ? 1e-4 : -tol); // badly conditioned ones
                else check(kCases[k].expr, l, got, ref, !tol && strstr(kCases[k].expr, "loop") ? 1e-15 : tol);
            }
        if (!g_variant && !fma_bit) printf("ops: %zu IR instructions, %u temps\n", sh.m.code.size(), sh.m.temps);
    }
}

// ---- layouts: uniform and push constant blocks, storage with row-major matrices, shared memory, constants ----
void test_memory() {
    g_test = "memory";
    Shader sh;
    const double spec = 123.456;
    struct {
        double d;
        uint32_t b;
    } sd = {spec, 1};
    const SpecEntry se[2] = {{3, 0, 8}, {4, 8, 4}};
    sh.opt.float64 = true, sh.opt.spec = se, sh.opt.spec_count = 2, sh.opt.spec_data = &sd, sh.opt.spec_size = sizeof sd;
    if (!sh.load(R"(layout(local_size_x = 4) in;
struct S { float x; dvec3 v; double s; };
layout(std140, binding = 0) uniform U { float pad; double d; dvec3 v; S s[2]; layout(row_major) dmat3x4 rm; dmat2x3 cm; double a[4]; } u;
layout(push_constant) uniform P { double d; dvec2 v; layout(row_major) dmat2 m; } p;
layout(std430, binding = 1) buffer B { double o[4][40]; };
layout(std430, binding = 2) buffer R { layout(row_major) dmat4x3 rm; dmat3 cm; S s[3]; dvec4 tail[]; } r;
layout(constant_id = 3) const double kSpec = 1.5lf;
layout(constant_id = 4) const bool kFlag = false;
const dvec4 kTab[3] = dvec4[](dvec4(1.0, 2.0, 3.0, 4.0), dvec4(5.0, 6.0, 7.0, 8.0), dvec4(0.1lf, 0.2lf, 0.3lf, 0.4lf));
shared dvec3 sv[4];
shared double ss[4];
shared uint sp;
shared dmat2x3 sm[4];
void main() {
    uint l = gl_LocalInvocationIndex;
    const dvec3 kVec = dvec3(kSpec, 2.5lf, -3.5lf);
    o[l][0] = u.d, o[l][1] = u.v.z, o[l][2] = u.s[l & 1u].v.y, o[l][3] = u.s[1].s;
    o[l][4] = u.rm[l % 3u].w, o[l][5] = u.rm[2][l], o[l][6] = u.cm[l & 1u].z, o[l][7] = u.a[l], o[l][8] = u.v[l % 3u];
    o[l][9] = p.d, o[l][10] = p.v[l & 1u], o[l][11] = p.m[1].x, o[l][12] = (p.m * dvec2(1.0, 0.0)).y;
    if (l == 0u) r.rm[1] = dvec3(10.5, 20.5, 30.5), r.cm[2] = dvec3(1.0, 2.0, 3.0), r.s[1].v = dvec3(4.0, 5.0, 6.0), r.tail[1].zw = dvec2(7.0, 8.0), r.rm[3][2] = 44.0lf;
    if (l == 1u) r.s[2].s = 99.0lf, r.cm[l][l + 1u] = 55.0lf, r.tail[l - 1u][l + 2u] = 66.0lf;
    o[l][13] = r.rm[0].y, o[l][14] = r.tail[2].w, o[l][15] = r.tail[2][l];
    sv[l] = dvec3(double(l), 2.0, 3.0) * 1.5lf, ss[l] = double(l) + 0.25lf, sm[l] = dmat2x3(u.cm) * 2.0lf;
    sv[l][l % 3u] += 100.0lf;
    o[l][16] = sv[l].z, o[l][17] = sv[l].x, o[l][18] = ss[l], o[l][19] = sm[l][1].y, o[l][20] = sv[l][l % 3u];
    o[l][21] = kSpec, o[l][22] = kVec.x, o[l][23] = kVec.z, o[l][24] = kTab[l % 3u].w, o[l][25] = kTab[2][l], o[l][26] = kFlag ? kVec.y : 0.0lf;
    S s = u.s[0];
    s.v.x = 3.0lf;
    S t[2] = S[](s, u.s[1]);
    t[l & 1u].v[l & 1u] = 77.0lf;
    o[l][27] = t[0].v.x, o[l][28] = t[1].v.y, o[l][29] = t[l & 1u].v.z, o[l][30] = double(t[1].x);
})", "comp", Stage::kCompute)) return;
    std::vector<double> u(96), p(8);
    auto set_f = [](std::vector<double>& b, uint32_t byte, float f) { memcpy(reinterpret_cast<uint8_t*>(b.data()) + byte, &f, 4); };
    for (size_t k = 0; k < u.size(); ++k) u[k] = 0.1 * double(k) + 1;
    for (size_t k = 0; k < p.size(); ++k) p[k] = 0.3 * double(k) + 2;
    // std140: d 8, v 32, s[i] 64 + 96 i { x 0, v 32, s 56 }, rm (row_major, 4 rows of dvec3 stride 32) 256, cm 384, a 448 stride 16
    auto U = [&](uint32_t byte) { return u[byte / 8]; };
    set_f(u, 64 + 64, 2.5f);
    for (const UboBinding& b : sh.r.ubos) sh.mc.set_cbuf(b.cbuf, reinterpret_cast<uint8_t*>(u.data()), u.size() * 8);
    sh.mc.set_cbuf(0, reinterpret_cast<uint8_t*>(p.data()), p.size() * 8);
    // std430: rm (3 rows of dvec4 stride 32) 0, cm 96 stride 32, s[i] 192 + 64 i { x 0, v 32, s 56 }, tail 384
    std::vector<double> r(4 * 32);
    for (size_t k = 0; k < r.size(); ++k) r[k] = -0.7 * double(k);
    const std::vector<double> r0 = r;
    sh.sbuf[1].assign(4 * 40 * 8, 0), sh.shared.assign(1024, 0);
    sh.sbuf[2].assign(reinterpret_cast<uint8_t*>(r.data()), reinterpret_cast<uint8_t*>(r.data() + r.size()));
    if (sh.r.push_constant_size != 64) bad("push constant size " + std::to_string(sh.r.push_constant_size));
    if (const uint32_t b = 4 * 24 + 4 * 8 + 4 * 48; sh.m.shared_bytes != b && sh.m.shared_bytes != b + 4) bad("shared bytes " + std::to_string(sh.m.shared_bytes));
    // the offsets of s follow from the size of the first one, read them back from glslang's layout of S
    sh.run();
    for (uint32_t l = 0; l < 4; ++l) {
        double o[40];
        memcpy(o, &sh.sbuf[1][l * 320], 320);
        auto is = [&](int k, double ref) { check("o[" + std::to_string(k) + "]", l, o[k], ref, 0); };
        const uint32_t s0 = 64, s1 = 128, rm = 192, cm = 320, arr = 384; // S: x 0, v 32, s 56: 64 bytes
        is(0, U(8)), is(1, U(48)), is(2, U((l & 1 ? s1 : s0) + 40)), is(3, U(s1 + 56));
        is(4, U(rm + 3 * 32 + l % 3 * 8)), is(5, U(rm + l * 32 + 16)), is(6, U(cm + (l & 1) * 32 + 16)), is(7, U(arr + 16 * l)), is(8, U(32 + l % 3 * 8));
        is(9, p[0]), is(10, p[2 + (l & 1)]), is(11, p[4 + 1]), is(12, p[6]);
        is(13, r0[4]), is(14, r0[(384 + 64) / 8 + 3]), is(15, r0[(384 + 64) / 8 + l]);
        is(16, 4.5 + (l % 3 == 2 ? 100 : 0)), is(17, l * 1.5 + (l % 3 == 0 ? 100 : 0)), is(18, l + 0.25), is(19, 2 * U(cm + 32 + 8)), is(20, (l % 3 == 0 ? l * 1.5 : l % 3 == 1 ? 3 : 4.5) + 100);
        const double tab[3][4] = {{1, 2, 3, 4}, {5, 6, 7, 8}, {0.1, 0.2, 0.3, 0.4}};
        is(21, spec), is(22, spec), is(23, -3.5), is(24, tab[l % 3][3]), is(25, tab[2][l]), is(26, 2.5);
        is(27, l & 1 ? 3 : 77), is(28, l & 1 ? 77 : U(s1 + 40)), is(29, U((l & 1 ? s1 : s0) + 48)), is(30, 2.5);
    }
    std::vector<double> ref = r0;
    for (int k = 0; k < 3; ++k) ref[k * 4 + 1] = 10.5 + 10 * k, ref[(96 + 64) / 8 + k] = 1 + k, ref[(192 + 64 + 32) / 8 + k] = 4 + k;
    ref[2 * 4 + 3] = 44, ref[(384 + 32) / 8 + 2] = 7, ref[(384 + 32) / 8 + 3] = 8;
    ref[(192 + 128 + 56) / 8] = 99, ref[(96 + 32) / 8 + 2] = 55, ref[384 / 8 + 3] = 66;
    memcpy(r.data(), sh.sbuf[2].data(), r.size() * 8);
    for (size_t k = 0; k < r.size(); ++k) check("r at " + std::to_string(k * 8), 0, r[k], ref[k], 0);
}

// ---- what the compilers above do not write: spec constant operations, unordered comparisons, functions with structures ----
void test_asm() {
    g_test = "asm";
    struct Out {
        const char* id;
        double ref;
    };
    const Out outs[] = {
        {"%sc_x", 2.5}, {"%sc_z", -7}, {"%si_z", 4.5}, {"%ss_w", 2.5}, {"%ss_x", -7}, {"%sel_y", 4.5}, {"%fd", double(0.1f)}, {"%df_d", double(float(4.5))}, {"%spec", 4.5},
        {"%r_one", 0}, {"%r_ueq", 1}, {"%r_ult", 1}, {"%r_ult2", 0}, {"%r_ugt", 1}, {"%r_ule", 1}, {"%r_uge", 1}, {"%r_one2", 1}, {"%r_ueq2", 0}, {"%r_olt", 0},
        {"%rem", fmod(-7, 4.5)}, {"%fmod", -7 - 4.5 * floor(-7 / 4.5)}, {"%nmin", 4.5}, {"%nmin2", 4.5}, {"%nmax", 4.5}, {"%nmin3", -7}, {"%nmax3", 4.5}, {"%nclamp", 2.5},
        {"%mf_f", -0.0}, {"%mf_w", 4}, {"%mf_fy", 0.5}, {"%fr_m", -0.875}, {"%fr_ed", 3}, {"%fr_mz", 0.5625}, {"%ed", 2.5}, {"%idz", 4.5}, {"%undef_ok", 0}, {"%nul", 0},
    };
    std::string s = R"(OpCapability Shader
OpCapability Float64
%glsl = OpExtInstImport "GLSL.std.450"
OpMemoryModel Logical GLSL450
OpEntryPoint GLCompute %main "main"
OpExecutionMode %main LocalSize 4 1 1
OpDecorate %arr ArrayStride 8
OpDecorate %B BufferBlock
OpMemberDecorate %B 0 Offset 0
OpDecorate %buf DescriptorSet 0
OpDecorate %buf Binding 1
OpDecorate %spec SpecId 7
%void = OpTypeVoid
%fn = OpTypeFunction %void
%bool = OpTypeBool
%f32 = OpTypeFloat 32
%f64 = OpTypeFloat 64
%int = OpTypeInt 32 1
%i3 = OpTypeVector %int 3
%v2 = OpTypeVector %f64 2
%v3 = OpTypeVector %f64 3
%v4 = OpTypeVector %f64 4
%arr = OpTypeRuntimeArray %f64
%B = OpTypeStruct %arr
%pB = OpTypePointer Uniform %B
%pD = OpTypePointer Uniform %f64
%buf = OpVariable %pB Uniform
%i0 = OpConstant %int 0
%i1 = OpConstant %int 1
%i2 = OpConstant %int 2
%true = OpConstantTrue %bool
%false = OpConstantFalse %bool
%one = OpConstant %f64 1
%zero = OpConstant %f64 0
%d1 = OpConstant %f64 2.5
%d2 = OpConstant %f64 -7
%tenth = OpConstant %f32 0.1
%b2t = OpTypeVector %bool 2
%tf = OpConstantComposite %b2t %true %false
%spec = OpSpecConstant %f64 1
%sv3 = OpSpecConstantComposite %v3 %d1 %spec %d2
%sv2 = OpSpecConstantComposite %v2 %d1 %d2
%null3 = OpConstantNull %v3
%nul = OpConstantNull %f64
%undef_ok = OpUndef %f64
%sc_x = OpSpecConstantOp %f64 CompositeExtract %sv3 0
%sc_z = OpSpecConstantOp %f64 CompositeExtract %sv3 2
%ins3 = OpSpecConstantOp %v3 CompositeInsert %spec %null3 2
%si_z = OpSpecConstantOp %f64 CompositeExtract %ins3 2
%sh4 = OpSpecConstantOp %v4 VectorShuffle %sv3 %sv2 2 1 0 3
%ss_w = OpSpecConstantOp %f64 CompositeExtract %sh4 3
%ss_x = OpSpecConstantOp %f64 CompositeExtract %sh4 0
%two4 = OpSpecConstantComposite %v2 %spec %spec
%sel2 = OpSpecConstantOp %v2 Select %tf %sv2 %two4
%sel_y = OpSpecConstantOp %f64 CompositeExtract %sel2 1
%fd = OpSpecConstantOp %f64 FConvert %tenth
%df = OpSpecConstantOp %f32 FConvert %spec
%nan = OpConstant %f64 !0 !0x7ff80000
%modf_t = OpTypeStruct %v3 %v3
%frexp_t = OpTypeStruct %v3 %i3
%main = OpFunction %void None %fn
%entry = OpLabel
%df_d = OpFConvert %f64 %df
)";
    auto cmp = [&](const char* id, const char* op, const char* a, const char* b) {
        s += std::string("%b_") + id + " = " + op + " %bool " + a + " " + b + "\n%r_" + id + " = OpSelect %f64 %b_" + id + " %one %zero\n";
    };
    cmp("one", "OpFOrdNotEqual", "%nan", "%spec"), cmp("ueq", "OpFUnordEqual", "%nan", "%spec"), cmp("ult", "OpFUnordLessThan", "%nan", "%spec"), cmp("ult2", "OpFUnordLessThan", "%spec", "%d2");
    cmp("ugt", "OpFUnordGreaterThan", "%spec", "%nan"), cmp("ule", "OpFUnordLessThanEqual", "%nan", "%spec"), cmp("uge", "OpFUnordGreaterThanEqual", "%nan", "%nan");
    cmp("one2", "OpFOrdNotEqual", "%d2", "%spec"), cmp("ueq2", "OpFUnordEqual", "%d2", "%spec"), cmp("olt", "OpFOrdLessThan", "%nan", "%spec");
    s += R"(%rem = OpFRem %f64 %d2 %spec
%fmod = OpFMod %f64 %d2 %spec
%nmin = OpExtInst %f64 %glsl NMin %nan %spec
%nmin2 = OpExtInst %f64 %glsl NMin %spec %nan
%nmax = OpExtInst %f64 %glsl NMax %nan %spec
%nmin3 = OpExtInst %f64 %glsl NMin %spec %d2
%nmax3 = OpExtInst %f64 %glsl NMax %d2 %spec
%nclamp = OpExtInst %f64 %glsl NClamp %nan %d1 %spec
%x3 = OpCompositeConstruct %v3 %d2 %spec %spec
%mf = OpExtInst %modf_t %glsl ModfStruct %x3
%mf_f = OpCompositeExtract %f64 %mf 0 0
%mf_fy = OpCompositeExtract %f64 %mf 0 2
%mf_w = OpCompositeExtract %f64 %mf 1 2
%fr = OpExtInst %frexp_t %glsl FrexpStruct %x3
%fr_m = OpCompositeExtract %f64 %fr 0 0
%fr_mz = OpCompositeExtract %f64 %fr 0 2
%fr_e = OpCompositeExtract %int %fr 1 2
%fr_ed = OpConvertSToF %f64 %fr_e
%ed = OpVectorExtractDynamic %f64 %sv3 %i0
%id = OpVectorInsertDynamic %v3 %null3 %spec %i2
%idz = OpCompositeExtract %f64 %id 2
)";
    uint32_t n = 0;
    std::string consts, stores;
    for (const Out& o : outs) {
        consts += "%k" + std::to_string(n) + " = OpConstant %int " + std::to_string(n + 1000) + "\n";
        stores += "%p" + std::to_string(n) + " = OpAccessChain %pD %buf %i0 %k" + std::to_string(n) + "\nOpStore %p" + std::to_string(n) + " " + o.id + "\n", ++n;
    }
    s.insert(s.find("%main ="), consts);
    Shader sh;
    const double spec = 4.5;
    const SpecEntry se{7, 0, 8};
    sh.opt.float64 = true, sh.opt.spec = &se, sh.opt.spec_count = 1, sh.opt.spec_data = &spec, sh.opt.spec_size = 8;
    if (!sh.load(s + stores + "OpReturn\nOpFunctionEnd\n", "comp", Stage::kCompute)) return;
    sh.sbuf[1].assign((1000 + n) * 8, 0);
    sh.run();
    for (uint32_t k = 0; k < n; ++k) {
        double d;
        memcpy(&d, &sh.sbuf[1][(1000 + k) * 8], 8);
        check(outs[k].id, 0, d, outs[k].ref, strstr(outs[k].id, "mod") || strstr(outs[k].id, "rem") ? 1e-14 : 0);
    }
}

// ---- interfaces ----
void test_io() {
    g_test = "io";
    Shader vs;
    vs.opt.float64 = true;
    if (!vs.load(R"(layout(location = 0) in dvec3 a;
layout(location = 2) in dvec4 b;
layout(location = 4) in dmat2x3 m;
layout(location = 8) in dvec2 c;
layout(location = 9) in double d[2];
layout(location = 0) flat out dvec3 oa;
layout(location = 2) flat out double od;
layout(location = 2, component = 2) flat out double oe;
layout(location = 3) flat out dmat2x4 om;
layout(location = 7) flat out struct { dvec4 v; float f; double s; } os;
void main() { gl_Position = vec4(a, 1.0); oa = a.zyx; od = b.w; oe = d[1]; om = dmat2x4(dvec4(m[1], c.y), dvec4(m[0], c.x)); os.v = b; os.f = float(a.x); os.s = d[0]; })", "vert", Stage::kVertex)) return;
    auto val = [](uint32_t loc, uint32_t k, uint32_t l) { return loc + 0.25 * k + 0.01 * l; };
    for (uint32_t loc = 0; loc < 11; ++loc)
        for (uint32_t l = 0; l < 4; ++l) vs.in(loc, l, 0, val(loc, 0, l)), vs.in(loc, l, 2, val(loc, 1, l));
    vs.run();
    for (uint32_t l = 0; l < 4; ++l) {
        check("oa.x", l, vs.out(0, l, 0), val(1, 0, l), 0), check("oa.y", l, vs.out(0, l, 2), val(0, 1, l), 0), check("oa.z", l, vs.out(1, l, 0), val(0, 0, l), 0);
        check("od", l, vs.out(2, l, 0), val(3, 1, l), 0), check("oe", l, vs.out(2, l, 2), val(10, 0, l), 0);
        check("om[0].z", l, vs.out(4, l, 0), val(7, 0, l), 0), check("om[0].w", l, vs.out(4, l, 2), val(8, 1, l), 0), check("om[1].y", l, vs.out(5, l, 2), val(4, 1, l), 0);
        check("os.v.w", l, vs.out(8, l, 2), val(3, 1, l), 0), check("os.s", l, vs.out(10, l, 0), val(9, 0, l), 0);
    }
    for (const Io& i : vs.m.inputs) if (i.sem == Sem::kGeneric && (i.index == 1 || i.index == 9) && i.mask != 3) bad("input mask " + std::to_string(i.index));
    for (const IoBinding& b : vs.r.inputs) if (b.builtin == kNoBinding && b.type != BaseType::kDouble) bad("reflection without doubles");

    Shader fs;
    fs.opt.float64 = true;
    if (!fs.load(R"(layout(location = 0) flat in dvec3 a[2];
layout(location = 4) flat in double d;
layout(location = 5) flat in int k;
layout(location = 0) out vec4 o;
void main() { o = vec4(a[k].z, a[1][k + 1], d, float(a[0].x < d)); })", "frag", Stage::kFragment)) return;
    for (const Io& i : fs.m.inputs) if (i.interp != Interp::kFlat) bad("doubles not flat");
    for (uint32_t loc = 0; loc < 5; ++loc)
        for (uint32_t l = 0; l < 4; ++l) fs.in(loc, l, 0, val(loc, 0, l)), fs.in(loc, l, 2, val(loc, 1, l));
    for (uint32_t l = 0; l < 4; ++l) fs.mc.in(fs.find(fs.m.inputs, Sem::kGeneric, 5))->v[0][l] = l & 1;
    fs.run();
    for (uint32_t l = 0; l < 4; ++l) {
        auto o = [&](uint32_t c) { float f; memcpy(&f, &fs.mc.out(0)->v[c][l], 4); return double(f); };
        check("fs.x", l, o(0), float(val(l & 1 ? 3 : 1, 0, l)), 0), check("fs.y", l, o(1), float(l & 1 ? val(3, 0, l) : val(2, 1, l)), 0), check("fs.z", l, o(2), float(val(4, 0, l)), 0), check("fs.w", l, o(3), 1, 0);
    }

    Shader tc;
    tc.opt.float64 = true;
    if (!tc.load(R"(layout(vertices = 4) out;
layout(location = 0) in dvec3 a[];
layout(location = 2) in double s[][3];
layout(location = 0) out dvec3 oa[];
layout(location = 2) out dvec4 ob[][2];
layout(location = 6) patch out dvec3 op[2];
void main() {
    int i = gl_InvocationID, n = (i + 1) & 3;
    oa[gl_InvocationID] = a[n] + s[i][n % 3];
    ob[gl_InvocationID][i & 1] = dvec4(a[i], 0.0);
    ob[gl_InvocationID][i & 1][n] = 50.0lf;
    ob[gl_InvocationID][1 - (i & 1)] = dvec4(a[n][n % 3]);
    if (i == 2) op[1] = a[3].zyx, op[0].y = 8.5lf;
    gl_TessLevelOuter[0] = 1.0;
})", "tesc", Stage::kTessCtrl)) return;
    const interp::Info& ti = interp::info(tc.p);
    tc.patch.assign(interp::patch_words(ti), 0);
    const uint32_t vertex[4] = {0, 1, 2, 3};
    tc.mc.set_patch(tc.patch.data(), vertex, 4);
    for (uint32_t i = 0; i < tc.m.inputs.size(); ++i)
        for (uint32_t l = 0; l < 4; ++l)
            if (tc.m.inputs[i].sem == Sem::kInvocationId) tc.mc.in(i)->v[0][l] = l;
    auto tv = [](uint32_t loc, uint32_t k, uint32_t v) { return loc * 10 + k + v * 0.125; };
    for (uint32_t v = 0; v < 4; ++v)
        for (uint32_t loc = 0; loc < 5; ++loc)
            for (uint32_t l = 0; l < 4; ++l) tc.in(loc, l, 0, tv(loc, 0, v), v), tc.in(loc, l, 2, tv(loc, 1, v), v);
    tc.run();
    auto pw = [&](uint32_t v, Sem s, uint32_t loc, uint32_t word) {
        const uint32_t o = interp::find_output(tc.p, s, static_cast<uint8_t>(loc));
        double d = 0;
        if (o == ~0u) return bad("no patch output"), d;
        memcpy(&d, &tc.patch[interp::patch_word(ti, v, o, word)], 8);
        return d;
    };
    for (uint32_t i = 0; i < 4; ++i) {
        const uint32_t n = (i + 1) & 3;
        auto a = [&](uint32_t v, uint32_t c) { return tv(c / 2, c & 1, v); };
        for (uint32_t c = 0; c < 3; ++c) check("oa", i, pw(i, Sem::kGeneric, c / 2, c % 2 * 2), a(n, c) + tv(2 + n % 3, 0, i), 0);
        for (uint32_t c = 0; c < 4; ++c) {
            check("ob", i, pw(i, Sem::kGeneric, 2 + 2 * (i & 1) + c / 2, c % 2 * 2), c == n ? 50 : c < 3 ? a(i, c) : 0, 0);
            check("ob'", i, pw(i, Sem::kGeneric, 4 - 2 * (i & 1) + c / 2, c % 2 * 2), a(n, n % 3), 0);
        }
    }
    for (uint32_t c = 0; c < 3; ++c) check("op", c, pw(0, Sem::kPatch, 8 + c / 2, c % 2 * 2), tv((2 - c) / 2, (2 - c) & 1, 3), 0);
    check("op[0].y", 0, pw(0, Sem::kPatch, 6, 2), 8.5, 0);
}

void test_off() {
    g_test = "off";
    Shader sh;
    ++g_checks;
    if (sh.load("layout(location = 0) out vec4 o; layout(push_constant) uniform P { double d; }; void main() { o = vec4(d); }", "frag", Stage::kFragment, false)) bad("doubles without the option");
}

} // namespace

int main() {
    for (g_variant = 0; g_variant < 3; ++g_variant) test_ops(), test_memory(), test_io(), test_off();
    g_variant = 0, test_asm();
    printf("%d checks, %d failed\n", g_checks, g_fail);
    return g_fail != 0;
}
