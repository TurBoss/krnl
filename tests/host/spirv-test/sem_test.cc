// Host test: SPIR-V frontend semantics, GLSL compiled with glslang / glslc, executed on the IR interpreter
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "core/shader/spirv.h"
#include "core/shader/interp.h"
#include "core/shader/tgsi.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include <initializer_list>

using namespace gpu::shader;

static const char* kWork = "objs/host/spirv-test/work";
static int g_fail, g_checks, g_variant, g_backend;
static const char* g_test = "";

static const char* variant_name(int v) { return v == 0 ? "glslang" : v == 1 ? "glslc-O" : "glslang-Os"; }

static bool compile_glsl(const std::string& src, const char* stage, int variant, std::vector<uint32_t>& out) {
    const std::string in = std::string(kWork) + "/s." + stage, spv = std::string(kWork) + "/s.spv";
    FILE* f = fopen(in.c_str(), "w");
    if (!f) return false;
    fputs(src.c_str(), f);
    fclose(f);
    remove(spv.c_str());
    std::string cmd;
    if (variant == 1) cmd = "glslc --target-env=vulkan1.0 -O -o " + spv + " " + in + " >/dev/null 2>&1";
    else cmd = std::string("glslangValidator -V --target-env vulkan1.0 ") + (variant == 2 ? "-Os " : "") + "-o " + spv + " " + in + " >/dev/null 2>&1";
    if (system(cmd.c_str()) != 0) {
        printf("FAIL %s: glsl compile failed\n", g_test);
        ++g_fail;
        return false;
    }
    f = fopen(spv.c_str(), "rb");
    if (!f) return false;
    std::vector<uint8_t> b;
    uint8_t buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) b.insert(b.end(), buf, buf + n);
    fclose(f);
    out.resize(b.size() / 4);
    memcpy(out.data(), b.data(), out.size() * 4);
    return true;
}

static uint32_t fbits(float f) {
    uint32_t u;
    memcpy(&u, &f, 4);
    return u;
}
static float bitsf(uint32_t u) {
    float f;
    memcpy(&f, &u, 4);
    return f;
}

extern "C" {
void* tr_create(const char* text, int fs);
void tr_set_input(void* p, unsigned idx, unsigned lane, const uint32_t v[4]);
void tr_set_sv(void* p, unsigned idx, unsigned lane, const uint32_t v[4]);
void tr_set_const(void* p, unsigned buf, const void* data, unsigned size);
unsigned tr_run(void* p);
void tr_get_output(void* p, unsigned idx, unsigned lane, uint32_t v[4]);
void tr_destroy(void* p);
void tr_set_shadow(unsigned unit, int shadow);
}

static bool is_shadow(TexTarget t) {
    return t == TexTarget::kShadow1D || t == TexTarget::kShadow2D || t == TexTarget::kShadowCube || t == TexTarget::kShadow2DArray;
}

// IR side of the echo sampler: converts the IR operand layout to the TGSI canonical arguments
// (coordinates, shadow reference at the TGSI reference index, lod / bias) and encodes them like the tgsi_exec shim.
static void ir_echo(void*, const interp::TexReq& q) {
    int dim = 2, ref = -1;
    switch (q.target) {
    case TexTarget::k1D: dim = 1; break;
    case TexTarget::k3D: case TexTarget::kCube: case TexTarget::k2DArray: dim = 3; break;
    case TexTarget::k1DArray: dim = 2; break;
    case TexTarget::kCubeArray: dim = 4; break;
    case TexTarget::kShadow1D: dim = 1, ref = 2; break;
    case TexTarget::kShadow2D: dim = 2, ref = 2; break;
    case TexTarget::kShadowCube: dim = 3, ref = 3; break;
    case TexTarget::kShadow2DArray: dim = 3, ref = 3; break;
    default: break;
    }
    for (uint32_t l = 0; l < 4; ++l) {
        auto f = [&](int src, int c) { return bitsf(q.src[src]->v[c][l]); };
        auto i = [&](int src, int c) { return static_cast<int32_t>(q.src[src]->v[c][l]); };
        if (q.op == Op::kTxs) {
            const int lv = i(0, 0);
            const uint32_t d[4] = {uint32_t(lv + 10), uint32_t(lv + 20), uint32_t(lv + 30), 7};
            for (int c = 0; c < 4; ++c) q.dst->v[c][l] = d[c];
            continue;
        }
        if (q.op == Op::kTxf) {
            const float d[4] = {float(i(0, 0)), dim >= 2 ? float(i(0, 1)) : 0.0f, (dim >= 3 ? float(i(0, 2)) : 0.0f) + 64.0f * q.unit, float(i(1, 0))};
            for (int c = 0; c < 4; ++c) q.dst->v[c][l] = fbits(d[c]);
            continue;
        }
        float a[5] = {0, 0, 0, 0, 0}, dx = 0, dy = 0;
        int control = 0;
        for (int c = 0; c < dim; ++c) a[c] = f(0, c);
        if (ref >= 0) a[ref] = f(0, dim);
        if (q.op == Op::kTxp) {
            const float w = f(0, 3);
            for (int c = 0; c < 4; ++c) a[c] /= w;
        }
        if (q.op == Op::kTxb) control = 1, a[4] = f(1, 0);
        if (q.op == Op::kTxl) control = 2, a[4] = f(1, 0);
        if (q.op == Op::kTxd) control = 4, dx = f(1, 0), dy = f(2, 0);
        float o[4];
        if (is_shadow(q.target)) {
            o[0] = o[1] = o[2] = o[3] = a[0] + 4 * a[1] + 16 * a[2] + 64 * a[3] + 256 * a[4] + 1024 * static_cast<float>(control);
        } else {
            o[0] = a[0], o[1] = a[1], o[2] = a[2] + 64.0f * q.unit;
            o[3] = a[3] + 16 * a[4] + 256 * static_cast<float>(control) + 4096 * dx + 65536 * dy;
        }
        for (int c = 0; c < 4; ++c) q.dst->v[c][l] = fbits(o[c]);
    }
}

// Runs a shader on the IR interpreter and, from the emitted TGSI, on Mesa's tgsi_exec.
struct Shader {
    void* tr = nullptr;
    int be = 0;
    uint32_t tmask = 0;
    Module m;
    SpirvReflection r;
    interp::Program* p = nullptr;
    interp::Machine mc;
    bool ok = false;
    ~Shader() {
        if (p) interp::destroy(p);
        tr_destroy(tr);
    }
    uint32_t sel(uint32_t lb) {
        be = g_backend = static_cast<int>(lb / 4);
        return lb % 4;
    }
    bool load(const std::string& src, Stage st, const SpirvOptions* o = nullptr) {
        std::vector<uint32_t> w;
        if (!compile_glsl(src, st == Stage::kFragment ? "frag" : "vert", g_variant, w)) return false;
        SpirvOptions opt = o ? *o : SpirvOptions{};
        opt.stage = st;
        SpirvError e;
        if (!spirv_to_ir(w.data(), w.size(), opt, m, &r, &e)) {
            printf("FAIL %s [%s]: frontend: %s (word %u op %u)\n", g_test, variant_name(g_variant), e.msg, e.word, e.opcode);
            ++g_fail;
            return false;
        }
        gpu::Vec<char> t;
        const char* te = nullptr;
        TgsiOptions to;
        to.indirect_temp_writes = false; // tgsi_exec stores indirect destinations with lane 0's address only
        if (!emit_tgsi(m, t, &te) || !emit_tgsi(m, to, t, &te)) {
            printf("FAIL %s [%s]: tgsi: %s\n", g_test, variant_name(g_variant), te ? te : "?");
            ++g_fail;
        } else {
            static int seq;
            char path[256];
            snprintf(path, sizeof path, "%s/%s_%s_%d.tgsi", kWork, g_test, variant_name(g_variant), seq++);
            if (FILE* f = fopen(path, "w")) fputs(t.data(), f), fclose(f);
            tr = tr_create(t.data(), st == Stage::kFragment);
            if (!tr) printf("FAIL %s [%s]: tgsi_exec rejected the TGSI\n", g_test, variant_name(g_variant)), ++g_fail;
        }
        p = interp::create(m);
        for (const Sampler& sp : m.samplers) tr_set_shadow(sp.unit, is_shadow(sp.target));
        mc.set_tex(ir_echo, nullptr);
        if (!p || !mc.bind(p)) {
            printf("FAIL %s: interpreter setup\n", g_test);
            ++g_fail;
            return false;
        }
        return ok = true;
    }
    int find(const gpu::Vec<Io>& v, Sem s, uint32_t idx) {
        for (uint32_t i = 0; i < v.size(); ++i)
            if (v[i].sem == s && v[i].index == idx) return static_cast<int>(i);
        return -1;
    }
    void in(Sem s, uint32_t idx, uint32_t lane, const uint32_t v[4]) {
        const int i = find(m.inputs, s, idx);
        if (i < 0) return;
        for (int c = 0; c < 4; ++c) mc.in(i)->v[c][lane] = v[c];
        if (!tr) return;
        if (s == Sem::kVertexId || s == Sem::kInstanceId) {
            uint32_t k = 0;
            for (int j = 0; j < i; ++j) k += m.inputs[j].sem == Sem::kVertexId || m.inputs[j].sem == Sem::kInstanceId;
            tr_set_sv(tr, k, lane, v);
        } else {
            tr_set_input(tr, m.stage == Stage::kFragment ? static_cast<uint32_t>(i) : idx, lane, v);
        }
    }
    void inf(uint32_t loc, uint32_t lane, float x, float y = 0, float z = 0, float w = 0) {
        const uint32_t v[4] = {fbits(x), fbits(y), fbits(z), fbits(w)};
        in(Sem::kGeneric, loc, lane, v);
    }
    void ini(uint32_t loc, uint32_t lane, uint32_t x, uint32_t y = 0, uint32_t z = 0, uint32_t w = 0) {
        const uint32_t v[4] = {x, y, z, w};
        in(Sem::kGeneric, loc, lane, v);
    }
    uint32_t out(uint32_t loc, uint32_t lane, int c, Sem s = Sem::kColor) {
        const int i = find(m.outputs, s, loc);
        if (i < 0) return 0xdeadbeefu;
        if (!be) return mc.out(i)->v[c][lane];
        if (!tr) return 0xdeadbeefu;
        uint32_t v[4];
        tr_get_output(tr, i, lane, v);
        return v[s == Sem::kDepth ? 2 : c];
    }
    float outf(uint32_t loc, uint32_t lane, int c) { return bitsf(out(loc, lane, c)); }
    void ubo(uint32_t set, uint32_t binding, const void* data, size_t n) {
        for (const UboBinding& u : r.ubos)
            if (u.set == set && u.binding == binding) cbuf(u.cbuf, data, n);
    }
    void cbuf(uint16_t b, const void* data, size_t n) {
        mc.set_cbuf(b, static_cast<const uint8_t*>(data), n);
        if (tr) tr_set_const(tr, b, data, static_cast<unsigned>(n));
    }
    void push(const void* data, size_t n) { cbuf(0, data, n); }
    uint32_t run(bool quad = true) {
        if (tr) tmask = tr_run(tr);
        return mc.run(interp::kAllLanes, quad);
    }
};

static void check_f(const char* what, uint32_t lane, double got, double ref, double tol) {
    ++g_checks;
#ifdef MUTATE
    ref = ref * 1.01 + 0.01;
#endif
    const double err = fabs(got - ref), lim = tol * (1.0 + fabs(ref));
#ifdef MUTATE
    if (err <= lim || (std::isnan(got) && std::isnan(ref))) printf("PASS-MUT %s %s lane %u %g %g\n", g_test, what, lane, got, ref);
#endif
    if (!(err <= lim) && !(std::isnan(got) && std::isnan(ref))) {
        printf("FAIL %s [%s/%s] %s lane %u: got %.9g expected %.9g\n", g_test, variant_name(g_variant), g_backend ? "tgsi" : "ir", what, lane, got, ref);
        ++g_fail;
    }
}

static void check_u(const char* what, uint32_t lane, uint32_t got, uint32_t ref) {
    ++g_checks;
#ifdef MUTATE
    ref ^= 1;
#endif
    if (got != ref) {
        printf("FAIL %s [%s/%s] %s lane %u: got 0x%08x (%d) expected 0x%08x (%d)\n", g_test, variant_name(g_variant), g_backend ? "tgsi" : "ir", what, lane, got,
               int(got), ref, int(ref));
        ++g_fail;
    }
}

// Float library functions against libm
static void test_float_math() {
    g_test = "float_math";
    Shader s;
    if (!s.load(R"(#version 450
layout(location = 0) in vec4 a;
layout(location = 1) in vec4 b;
layout(location = 0) out vec4 o0;
layout(location = 1) out vec4 o1;
layout(location = 2) out vec4 o2;
layout(location = 3) out vec4 o3;
layout(location = 4) out vec4 o4;
layout(location = 5) out vec4 o5;
layout(location = 6) out vec4 o6;
layout(location = 7) out vec4 o7;
void main() {
    o0 = vec4(atan(a.x, b.x), asin(clamp(a.y, -1.0, 1.0)), acos(clamp(a.z, -1.0, 1.0)), atan(a.w));
    o1 = vec4(sinh(a.x), cosh(a.y), tanh(a.z), asinh(a.w));
    o2 = vec4(acosh(abs(b.x) + 1.0), atanh(clamp(b.y, -0.9, 0.9)), exp(b.z), log(abs(b.w) + 0.5));
    o3 = vec4(pow(abs(a.x) + 0.1, b.y), inversesqrt(abs(a.y) + 0.1), sqrt(abs(b.z)), exp2(b.w));
    o4 = vec4(fract(a.x), mod(a.y, b.y), sign(a.z), smoothstep(-1.0, 1.0, a.w));
    o5 = vec4(step(a.x, b.x), mix(a.y, b.y, 0.25), fma(a.z, b.z, a.w), radians(a.w) + degrees(b.x));
    vec3 n = normalize(b.xyz), i = normalize(a.xyz);
    o6 = vec4(length(a), distance(a.xy, b.xy), refract(i, n, 0.66).yz);
    o7 = vec4(cross(a.xyz, b.xyz), faceforward(a.x, b.x, a.y) + reflect(i, n).x + tan(a.x * 0.3) + log2(abs(a.z) + 1.0));
})", Stage::kFragment))
        return;
    const float A[4][4] = {{0.5f, 0.25f, -0.75f, 2.0f}, {-1.25f, -0.9f, 0.3f, -0.4f}, {2.5f, 1.0f, -1.0f, 7.5f}, {-0.1f, 0.0f, 0.999f, -3.0f}};
    const float B[4][4] = {{1.5f, 2.0f, 0.5f, -1.0f}, {-2.0f, 0.5f, -1.5f, 3.0f}, {0.0f, -0.3f, 2.0f, 0.25f}, {-0.5f, 1.1f, -0.25f, -6.0f}};
    for (uint32_t l = 0; l < 4; ++l) s.inf(0, l, A[l][0], A[l][1], A[l][2], A[l][3]), s.inf(1, l, B[l][0], B[l][1], B[l][2], B[l][3]);
    s.run();
    const double tol = 2e-5;
    for (uint32_t lb = 0; lb < 8; ++lb) {
        const uint32_t l = s.sel(lb);
        const double ax = A[l][0], ay = A[l][1], az = A[l][2], aw = A[l][3], bx = B[l][0], by = B[l][1], bz = B[l][2], bw = B[l][3];
        auto cl = [](double x, double lo, double hi) { return x < lo ? lo : x > hi ? hi : x; };
        check_f("atan2", l, s.outf(0, l, 0), atan2(ax, bx), tol);
        check_f("asin", l, s.outf(0, l, 1), asin(cl(ay, -1, 1)), tol);
        check_f("acos", l, s.outf(0, l, 2), acos(cl(az, -1, 1)), tol);
        check_f("atan", l, s.outf(0, l, 3), atan(aw), tol);
        check_f("sinh", l, s.outf(1, l, 0), sinh(ax), tol);
        check_f("cosh", l, s.outf(1, l, 1), cosh(ay), tol);
        check_f("tanh", l, s.outf(1, l, 2), tanh(az), tol);
        check_f("asinh", l, s.outf(1, l, 3), asinh(aw), tol);
        check_f("acosh", l, s.outf(2, l, 0), acosh(fabs(bx) + 1), tol);
        check_f("atanh", l, s.outf(2, l, 1), atanh(cl(by, -0.9, 0.9)), tol);
        check_f("exp", l, s.outf(2, l, 2), exp(bz), tol);
        check_f("log", l, s.outf(2, l, 3), log(fabs(bw) + 0.5), tol);
        check_f("pow", l, s.outf(3, l, 0), pow(fabs(ax) + 0.1, by), tol);
        check_f("inversesqrt", l, s.outf(3, l, 1), 1 / sqrt(fabs(ay) + 0.1), tol);
        check_f("sqrt", l, s.outf(3, l, 2), sqrt(fabs(bz)), tol);
        check_f("exp2", l, s.outf(3, l, 3), exp2(bw), tol);
        check_f("fract", l, s.outf(4, l, 0), ax - floor(ax), tol);
        check_f("mod", l, s.outf(4, l, 1), ay - by * floor(ay / by), tol);
        check_f("sign", l, s.outf(4, l, 2), az > 0 ? 1 : az < 0 ? -1 : 0, tol);
        const double t = cl((aw + 1) / 2, 0, 1);
        check_f("smoothstep", l, s.outf(4, l, 3), t * t * (3 - 2 * t), tol);
        check_f("step", l, s.outf(5, l, 0), bx < ax ? 0 : 1, tol);
        check_f("mix", l, s.outf(5, l, 1), ay + (by - ay) * 0.25, tol);
        check_f("fma", l, s.outf(5, l, 2), az * bz + aw, tol);
        check_f("radians+degrees", l, s.outf(5, l, 3), aw * M_PI / 180 + bx * 180 / M_PI, tol);
        check_f("length", l, s.outf(6, l, 0), sqrt(ax * ax + ay * ay + az * az + aw * aw), tol);
        check_f("distance", l, s.outf(6, l, 1), sqrt((ax - bx) * (ax - bx) + (ay - by) * (ay - by)), tol);
        const double nl = sqrt(bx * bx + by * by + bz * bz), il = sqrt(ax * ax + ay * ay + az * az);
        const double n[3] = {bx / nl, by / nl, bz / nl}, i[3] = {ax / il, ay / il, az / il};
        const double d = n[0] * i[0] + n[1] * i[1] + n[2] * i[2], eta = 0.66f;
        const double k = 1 - eta * eta * (1 - d * d);
        for (int c = 1; c < 3; ++c)
            check_f("refract", l, s.outf(6, l, c + 1), k < 0 ? 0 : eta * i[c] - (eta * d + sqrt(k)) * n[c], tol);
        check_f("cross.x", l, s.outf(7, l, 0), ay * bz - az * by, tol);
        check_f("cross.y", l, s.outf(7, l, 1), az * bx - ax * bz, tol);
        check_f("cross.z", l, s.outf(7, l, 2), ax * by - ay * bx, tol);
        const double ff = ay * bx < 0 ? ax : -ax;
        check_f("faceforward+reflect+tan+log2", l, s.outf(7, l, 3), ff + (i[0] - 2 * d * n[0]) + tan(ax * 0.3f) + log2(fabs(az) + 1), tol);
    }
}

static int32_t ref_msb(int32_t v) {
    uint32_t u = v < 0 ? ~static_cast<uint32_t>(v) : static_cast<uint32_t>(v);
    return u ? 31 - __builtin_clz(u) : -1;
}

static uint32_t ref_half(float f) {
    _Float16 h = static_cast<_Float16>(f);
    uint16_t u;
    memcpy(&u, &h, 2);
    return u;
}

static float ref_unhalf(uint32_t u) {
    const uint16_t x = static_cast<uint16_t>(u);
    _Float16 h;
    memcpy(&h, &x, 2);
    return static_cast<float>(h);
}

// Integer, bit and packing operations (exact)
static void test_int_ops() {
    g_test = "int_ops";
    Shader s;
    if (!s.load(R"(#version 450
layout(location = 0) flat in ivec4 ia;
layout(location = 1) flat in uvec4 ua;
layout(location = 2) in vec4 fa;
layout(location = 0) out ivec4 o0;
layout(location = 1) out ivec4 o1;
layout(location = 2) out uvec4 o2;
layout(location = 3) out uvec4 o3;
layout(location = 4) out uvec4 o4;
layout(location = 5) out vec4 o5;
layout(location = 6) out ivec4 o6;
layout(location = 7) out uvec4 o7;
void main() {
    o0 = ivec4(findMSB(ia.x), findLSB(ia.y), bitCount(ia.z), bitfieldReverse(ia.w));
    o1 = ivec4(bitfieldExtract(ia.x, 3, 7), bitfieldInsert(ia.y, ia.z, 5, 9), ia.z / ia.w, abs(ia.x) % 13);
    uint hi, lo, c, br;
    umulExtended(ua.x, ua.y, hi, lo);
    uint sum = uaddCarry(ua.x, ua.y, c);
    uint dif = usubBorrow(ua.z, ua.w, br);
    o2 = uvec4(findMSB(ua.x), hi ^ lo, sum + c * 1000u, dif + br * 1000u);
    o3 = uvec4(packHalf2x16(fa.xy), packSnorm4x8(fa), packUnorm2x16(fa.zw), packUnorm4x8(fa * 0.5 + 0.5));
    o4 = uvec4(ua.x / ua.z, ua.y % ua.w, ua.x >> (ua.z & 31u), bitfieldExtract(ua.y, 4, 12));
    vec2 h = unpackHalf2x16(ua.x);
    vec4 sn = unpackSnorm4x8(ua.y);
    o5 = vec4(h.x + h.y * 1000.0, sn.x + sn.y + sn.z * 10.0 + sn.w * 100.0, unpackUnorm2x16(ua.z));
    int ihi, ilo;
    imulExtended(ia.x, ia.y, ihi, ilo);
    int e;
    float m = frexp(fa.x, e);
    o6 = ivec4(ihi, ia.y >> 3, ia.z << 5, int(m * 65536.0) + e * 100000);
    o7 = uvec4(floatBitsToUint(ldexp(fa.y, ia.w & 15)), uint(isnan(fa.z / fa.z)) + 2u * uint(isinf(fa.w / 0.0)), uint(ia.x / 0) + 7u, ua.y / (ua.z & 0u));
})", Stage::kFragment))
        return;
    const int32_t IA[4][4] = {{12345, -8, 0x7f00ff, 7}, {-1, 0x40000000, -5, -3}, {0, 6, 123, 1}, {-123456, 1, 0x1234, 0x10001}};
    const uint32_t UA[4][4] = {{0xdeadbeef, 0x12345678, 3, 7}, {1, 0xffffffff, 0x3c00bc00, 0x80000000}, {0, 0x7f81007f, 100, 1},
                               {0x80000000, 2, 0xffff0000, 5}};
    const float FA[4][4] = {{1.5f, -0.33f, 0.25f, 0.75f}, {-0.0f, 65504.0f, 1.0f, 0.0f}, {3.0e-6f, 1e-8f, -0.5f, 2.0f}, {-2.5f, 0.1f, 0.6f, 1.0f}};
    for (uint32_t l = 0; l < 4; ++l) {
        s.ini(0, l, IA[l][0], IA[l][1], IA[l][2], IA[l][3]);
        s.ini(1, l, UA[l][0], UA[l][1], UA[l][2], UA[l][3]);
        s.inf(2, l, FA[l][0], FA[l][1], FA[l][2], FA[l][3]);
    }
    s.run();
    for (uint32_t lb = 0; lb < 8; ++lb) {
        const uint32_t l = s.sel(lb);
        const int32_t* a = IA[l];
        const uint32_t* u = UA[l];
        const float* f = FA[l];
        check_u("findMSB", l, s.out(0, l, 0), ref_msb(a[0]));
        check_u("findLSB", l, s.out(0, l, 1), a[1] ? __builtin_ctz(a[1]) : -1);
        check_u("bitCount", l, s.out(0, l, 2), __builtin_popcount(a[2]));
        uint32_t rv = 0;
        for (int b = 0; b < 32; ++b) rv |= ((static_cast<uint32_t>(a[3]) >> b) & 1u) << (31 - b);
        check_u("bitfieldReverse", l, s.out(0, l, 3), rv);
        check_u("bitfieldExtract", l, s.out(1, l, 0), static_cast<uint32_t>(static_cast<int32_t>(static_cast<uint32_t>(a[0]) << (32 - 10)) >> 25));
        const uint32_t im = ((1u << 9) - 1) << 5;
        check_u("bitfieldInsert", l, s.out(1, l, 1), (static_cast<uint32_t>(a[1]) & ~im) | ((static_cast<uint32_t>(a[2]) << 5) & im));
        check_u("idiv", l, s.out(1, l, 2), a[3] ? a[2] / a[3] : 0);
        check_u("imod", l, s.out(1, l, 3), (a[0] < 0 ? -a[0] : a[0]) % 13);
        const uint64_t p = uint64_t{u[0]} * u[1];
        check_u("findMSB(u)", l, s.out(2, l, 0), u[0] ? 31 - __builtin_clz(u[0]) : -1);
        check_u("umulExtended", l, s.out(2, l, 1), static_cast<uint32_t>(p >> 32) ^ static_cast<uint32_t>(p));
        const uint64_t sm = uint64_t{u[0]} + u[1];
        check_u("uaddCarry", l, s.out(2, l, 2), static_cast<uint32_t>(sm) + static_cast<uint32_t>(sm >> 32) * 1000u);
        check_u("usubBorrow", l, s.out(2, l, 3), u[2] - u[3] + (u[2] < u[3] ? 1000u : 0u));
        check_u("packHalf2x16", l, s.out(3, l, 0), ref_half(f[0]) | ref_half(f[1]) << 16);
        uint32_t ps = 0, pu = 0, p8 = 0;
        for (int c = 0; c < 4; ++c) {
            const float x = f[c] < -1 ? -1 : f[c] > 1 ? 1 : f[c];
            ps |= (static_cast<uint32_t>(static_cast<int32_t>(rintf(x * 127.0f))) & 0xffu) << (8 * c);
            const float y = f[c] * 0.5f + 0.5f, yc = y < 0 ? 0 : y > 1 ? 1 : y;
            p8 |= static_cast<uint32_t>(rintf(yc * 255.0f)) << (8 * c);
        }
        for (int c = 0; c < 2; ++c) {
            const float x = f[2 + c] < 0 ? 0 : f[2 + c] > 1 ? 1 : f[2 + c];
            pu |= static_cast<uint32_t>(rintf(x * 65535.0f)) << (16 * c);
        }
        check_u("packSnorm4x8", l, s.out(3, l, 1), ps);
        check_u("packUnorm2x16", l, s.out(3, l, 2), pu);
        check_u("packUnorm4x8", l, s.out(3, l, 3), p8);
        check_u("udiv", l, s.out(4, l, 0), u[2] ? u[0] / u[2] : 0);
        check_u("umod", l, s.out(4, l, 1), u[3] ? u[1] % u[3] : 0);
        check_u("ushr", l, s.out(4, l, 2), u[0] >> (u[2] & 31));
        check_u("bitfieldExtract(u)", l, s.out(4, l, 3), (u[1] >> 4) & 0xfff);
        check_f("unpackHalf2x16", l, s.outf(5, l, 0), ref_unhalf(u[0]) + ref_unhalf(u[0] >> 16) * 1000.0, 1e-6);
        double snv[4];
        for (int c = 0; c < 4; ++c) {
            const double v = static_cast<int8_t>(u[1] >> (8 * c)) / 127.0;
            snv[c] = v < -1 ? -1 : v;
        }
        check_f("unpackSnorm4x8", l, s.outf(5, l, 1), snv[0] + snv[1] + snv[2] * 10 + snv[3] * 100, 1e-6);
        check_f("unpackUnorm2x16.x", l, s.outf(5, l, 2), (u[2] & 0xffff) / 65535.0, 1e-6);
        check_f("unpackUnorm2x16.y", l, s.outf(5, l, 3), (u[2] >> 16) / 65535.0, 1e-6);
        const int64_t ip = int64_t{a[0]} * a[1];
        check_u("imulExtended", l, s.out(6, l, 0), static_cast<uint32_t>(static_cast<uint64_t>(ip) >> 32));
        check_u("ishr", l, s.out(6, l, 1), a[1] >> 3);
        check_u("shl", l, s.out(6, l, 2), static_cast<uint32_t>(a[2]) << 5);
        int e = 0;
        const float m = frexpf(f[0], &e);
        check_u("frexp", l, s.out(6, l, 3), static_cast<uint32_t>(static_cast<int32_t>(m * 65536.0f) + e * 100000));
        check_u("ldexp", l, s.out(7, l, 0), fbits(ldexpf(f[1], a[3] & 15)));
        check_u("isnan/isinf", l, s.out(7, l, 1), (f[2] == 0 ? 1u : 0u) + 2u * (f[3] != 0 ? 1u : 0u));
        check_u("idiv0", l, s.out(7, l, 2), 7u);
        check_u("udiv0", l, s.out(7, l, 3), 0u);
    }
}

// Control flow shared verbatim between GLSL and C++.
#define CF_SRC(...) #__VA_ARGS__ ; __VA_ARGS__
static const char* kCf = CF_SRC(
float f1(float x, int n) {
    float r = 0.0f;
    for (int i = 0; i < n; ++i) {
        if (i == 7) break;
        if ((i & 1) == 0) continue;
        r += x * float(i);
        if (r > 50.0f) return r;
    }
    return r * 0.5f;
}
int f2(int s) {
    int r = 0;
    switch (s & 7) {
    case 0: r = 10; break;
    case 1: r = 20;
    case 2: r += 3; break;
    case 5:
    case 6: {
        int j = 0;
        do { r += j; j++; } while (j < s);
    } break;
    default: r = -1; break;
    }
    return r;
}
float f3(float v, int s) {
    float acc = 0.0f;
    int i = 0;
    while (true) {
        if (i >= s) break;
        switch (i % 3) {
        case 0: acc += 1.0f; i++; continue;
        case 1: acc += 2.0f; break;
        default: if (acc > 10.0f) { i += 100; }
        }
        i++;
    }
    for (int x = 0; x < 4; x++) {
        for (int y = 0; y < 4; y++) {
            if (x == y) continue;
            if (x + y > s) break;
            acc += v * float(x * 4 + y);
        }
    }
    return acc;
}
float f4(float v, int s) {
    for (int a = 0; a < 5; a++) {
        int b = 0;
        while (b < 5) {
            if (a * b == s) return v + float(a * 10 + b);
            b++;
        }
    }
    return -v;
}
float f5(float v, int s) {
    float arr[6];
    for (int i = 0; i < 6; ++i) arr[i] = v * float(i);
    arr[s % 6] = -1.0f;
    float r = 0.0f;
    for (int i = 0; i < 6; ++i) r += arr[(i + s) % 6] * float(i + 1);
    return r;
}
int f6(int s) {
    int r = 0;
    for (int i = 0; i < 4; i++) {
        switch (s + i) {
        case 3: r += 1; continue;
        case 4: r += 10; break;
        case 9: return r + 1000;
        default: r += 100;
        }
        r *= 2;
    }
    return r;
}
float f7(float v, int s) {
    float r = v;
    int k = 0;
    do {
        k++;
        if (k == s) continue;
        r = r * 0.5f + float(k);
        if (r > 6.0f) break;
    } while (k < 8);
    return r + float(k) * 100.0f;
}
);

static void test_control_flow() {
    g_test = "control_flow";
    Shader s;
    const std::string src = std::string(R"(#version 450
layout(location = 0) flat in int s;
layout(location = 1) in float v;
layout(location = 0) out vec4 o0;
layout(location = 1) out vec4 o1;
)") + kCf + R"(
void main() {
    o0 = vec4(f1(v, s), float(f2(s)), f3(v, s), f4(v, s));
    o1 = vec4(f5(v, s), float(f6(s)), f7(v, s), 0.0);
})";
    if (!s.load(src, Stage::kFragment)) return;
    const float vs[] = {0.5f, -1.25f, 3.0f, 7.75f};
    for (int base = 0; base < 16; base += 4) {
        for (uint32_t l = 0; l < 4; ++l) s.ini(0, l, base + l), s.inf(1, l, vs[l]);
        s.run();
        for (uint32_t lb = 0; lb < 8; ++lb) {
            const uint32_t l = s.sel(lb);
            const int si = base + static_cast<int>(l);
            const float v = vs[l];
            check_f("f1", l, s.outf(0, l, 0), f1(v, si), 1e-6);
            check_f("f2", l, s.outf(0, l, 1), f2(si), 1e-6);
            check_f("f3", l, s.outf(0, l, 2), f3(v, si), 1e-6);
            check_f("f4", l, s.outf(0, l, 3), f4(v, si), 1e-6);
            check_f("f5", l, s.outf(1, l, 0), f5(v, si), 1e-6);
            check_f("f6", l, s.outf(1, l, 1), f6(si), 1e-6);
            check_f("f7", l, s.outf(1, l, 2), f7(v, si), 1e-6);
        }
    }
}

// std140 UBO / std430 push constant layouts with static and dynamic indexing
static void test_buffers() {
    g_test = "buffers";
    Shader s;
    if (!s.load(R"(#version 450
struct L { vec3 p; float r; vec2 q; float arr[3]; };
layout(std140, set = 0, binding = 0) uniform U {
    float f0;
    vec3 v3;
    float f1;
    mat3 m3;
    layout(row_major) mat2x3 rm;
    L l[2];
    int idx[4];
    vec4 tail;
} u;
layout(std140, set = 1, binding = 3) uniform V { vec4 x[3]; } vb[2];
layout(push_constant) uniform P { vec3 a; float b; float c[3]; vec2 d; } pc;
layout(location = 0) flat in int s;
layout(location = 0) out vec4 o0;
layout(location = 1) out vec4 o1;
layout(location = 2) out vec4 o2;
layout(location = 3) out vec4 o3;
layout(location = 4) out vec4 o4;
layout(location = 5) out vec4 o5;
layout(location = 6) out vec4 o6;
layout(location = 7) out vec4 o7;
void main() {
    o0 = vec4(u.f0, u.v3.y, u.f1, u.m3[1][2]);
    o1 = vec4(u.rm[1][2], u.rm[0][1], u.l[s].r, u.l[s].arr[s + 1]);
    o2 = vec4(intBitsToFloat(u.idx[s + 1]), u.tail.w, u.l[s].q.y, u.l[1 - s].p.z);
    o3 = vec4(pc.a.z, pc.b, pc.c[s + 1], pc.d.y);
    o4 = vec4(u.m3 * vec3(1.0, 10.0, 100.0), u.v3[s + 1]);
    o5 = vec4(u.rm * vec2(1.0, 10.0), u.rm[s][s + 1]);
    L x = u.l[s];
    o6 = vec4(x.p.x, x.arr[2], vb[1].x[s].y, vb[0].x[2].w);
    o7 = vec4(u.m3[s][s + 1], u.m3[s + 1].z, pc.c[2 - s], 0.0);
})", Stage::kFragment))
        return;
    std::vector<float> ub(96), vb0(12), vb1(12), pb(10);
    for (size_t i = 0; i < ub.size(); ++i) ub[i] = static_cast<float>(i);
    for (size_t i = 0; i < 12; ++i) vb0[i] = 1000.0f + i, vb1[i] = 2000.0f + i;
    for (size_t i = 0; i < pb.size(); ++i) pb[i] = 500.0f + i;
    s.ubo(0, 0, ub.data(), ub.size() * 4);
    s.ubo(1, 3, vb0.data(), 48);
    bool found = false;
    for (const UboBinding& b : s.r.ubos)
        if (b.set == 1 && b.binding == 3 && b.index == 1) s.cbuf(b.cbuf, vb1.data(), 48), found = true;
    if (!found) printf("FAIL buffers: no reflection for vb[1]\n"), ++g_fail;
    s.push(pb.data(), pb.size() * 4);
    for (uint32_t l = 0; l < 4; ++l) s.ini(0, l, l & 1);
    s.run();
    for (uint32_t lb = 0; lb < 8; ++lb) {
        const uint32_t l = s.sel(lb);
        const int k = l & 1;
        auto W = [](int byte) { return byte / 4.0; };
        check_f("f0", l, s.outf(0, l, 0), 0, 0);
        check_f("v3.y", l, s.outf(0, l, 1), W(20), 0);
        check_f("f1", l, s.outf(0, l, 2), W(28), 0);
        check_f("m3[1][2]", l, s.outf(0, l, 3), W(32 + 16 + 8), 0);
        check_f("rm[1][2]", l, s.outf(1, l, 0), W(80 + 32 + 4), 0);
        check_f("rm[0][1]", l, s.outf(1, l, 1), W(80 + 16), 0);
        check_f("l[s].r", l, s.outf(1, l, 2), W(128 + 80 * k + 12), 0);
        check_f("l[s].arr[s+1]", l, s.outf(1, l, 3), W(128 + 80 * k + 32 + 16 * (k + 1)), 0);
        check_u("idx[s+1]", l, s.out(2, l, 0), fbits(static_cast<float>(W(288 + 16 * (k + 1)))));
        check_f("tail.w", l, s.outf(2, l, 1), W(352 + 12), 0);
        check_f("l[s].q.y", l, s.outf(2, l, 2), W(128 + 80 * k + 20), 0);
        check_f("l[1-s].p.z", l, s.outf(2, l, 3), W(128 + 80 * (1 - k) + 8), 0);
        check_f("pc.a.z", l, s.outf(3, l, 0), 502, 0);
        check_f("pc.b", l, s.outf(3, l, 1), 503, 0);
        check_f("pc.c[s+1]", l, s.outf(3, l, 2), 504 + k + 1, 0);
        check_f("pc.d.y", l, s.outf(3, l, 3), 509, 0);
        for (int r = 0; r < 3; ++r) {
            double e = 0;
            const double vv[3] = {1, 10, 100};
            for (int c = 0; c < 3; ++c) e += W(32 + 16 * c + 4 * r) * vv[c];
            check_f("m3*v", l, s.outf(4, l, r), e, 1e-7);
            double e2 = 0;
            const double v2[2] = {1, 10};
            for (int c = 0; c < 2; ++c) e2 += W(80 + 16 * r + 4 * c) * v2[c];
            check_f("rm*v", l, s.outf(5, l, r), e2, 1e-7);
        }
        check_f("v3[s+1]", l, s.outf(4, l, 3), W(16 + 4 * (k + 1)), 0);
        check_f("rm[s][s+1]", l, s.outf(5, l, 3), W(80 + 16 * (k + 1) + 4 * k), 0);
        check_f("x.p.x", l, s.outf(6, l, 0), W(128 + 80 * k), 0);
        check_f("x.arr[2]", l, s.outf(6, l, 1), W(128 + 80 * k + 32 + 32), 0);
        check_f("vb[1].x[s].y", l, s.outf(6, l, 2), 2000 + 4 * k + 1, 0);
        check_f("vb[0].x[2].w", l, s.outf(6, l, 3), 1000 + 11, 0);
        check_f("m3[s][s+1]", l, s.outf(7, l, 0), W(32 + 16 * k + 4 * (k + 1)), 0);
        check_f("m3[s+1].z", l, s.outf(7, l, 1), W(32 + 16 * (k + 1) + 8), 0);
        check_f("pc.c[2-s]", l, s.outf(7, l, 2), 504 + 2 - k, 0);
    }
}

static void test_matrix() {
    g_test = "matrix";
    Shader s;
    if (!s.load(R"(#version 450
layout(location = 0) in vec4 c0;
layout(location = 1) in vec4 c1;
layout(location = 2) in vec4 c2;
layout(location = 3) in vec4 c3;
layout(location = 0) out vec4 o0;
layout(location = 1) out vec4 o1;
layout(location = 2) out vec4 o2;
layout(location = 3) out vec4 o3;
void main() {
    mat4 m = mat4(c0, c1, c2, c3);
    o0 = inverse(m) * vec4(1.0, 2.0, 3.0, 4.0);
    o1 = vec4(determinant(m), determinant(mat3(m)), determinant(mat2(m)), (transpose(m) * vec4(1.0, -1.0, 2.0, 0.5)).y);
    o2 = vec4(inverse(mat3(m)) * vec3(1.0, 2.0, 3.0), (inverse(mat2(m)) * vec2(1.0, 2.0)).y);
    o3 = (m * transpose(m))[2] + vec4(outerProduct(c0.xyz, c1.xy)[1], 0.0);
})", Stage::kFragment))
        return;
    double M[4][4][4]; // lane, column, row
    for (uint32_t l = 0; l < 4; ++l) {
        for (int c = 0; c < 4; ++c)
            for (int r = 0; r < 4; ++r) M[l][c][r] = (c == r ? 4.0 + l : 0.0) + 0.25 * ((c * 7 + r * 3 + l * 5) % 9) - 1.0;
        for (int c = 0; c < 4; ++c) s.inf(c, l, M[l][c][0], M[l][c][1], M[l][c][2], M[l][c][3]);
        for (int c = 0; c < 4; ++c)
            for (int r = 0; r < 4; ++r) M[l][c][r] = static_cast<float>(M[l][c][r]);
    }
    s.run();
    auto det = [](const double* a, int n) { // row-major n x n, Gaussian elimination
        double t[16];
        memcpy(t, a, sizeof(double) * n * n);
        double d = 1;
        for (int i = 0; i < n; ++i) {
            int p = i;
            for (int k = i + 1; k < n; ++k)
                if (fabs(t[k * n + i]) > fabs(t[p * n + i])) p = k;
            if (p != i) {
                for (int k = 0; k < n; ++k) std::swap(t[i * n + k], t[p * n + k]);
                d = -d;
            }
            d *= t[i * n + i];
            for (int k = i + 1; k < n; ++k) {
                const double f = t[k * n + i] / t[i * n + i];
                for (int j = i; j < n; ++j) t[k * n + j] -= f * t[i * n + j];
            }
        }
        return d;
    };
    auto solve = [&](const double* a, int n, const double* b, double* x) { // Cramer
        const double d = det(a, n);
        for (int c = 0; c < n; ++c) {
            double t[16];
            memcpy(t, a, sizeof(double) * n * n);
            for (int r = 0; r < n; ++r) t[r * n + c] = b[r];
            x[c] = det(t, n) / d;
        }
    };
    for (uint32_t lb = 0; lb < 8; ++lb) {
        const uint32_t l = s.sel(lb);
        double a4[16], a3[9], a2[4];
        for (int r = 0; r < 4; ++r)
            for (int c = 0; c < 4; ++c) a4[r * 4 + c] = M[l][c][r];
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 3; ++c) a3[r * 3 + c] = M[l][c][r];
        for (int r = 0; r < 2; ++r)
            for (int c = 0; c < 2; ++c) a2[r * 2 + c] = M[l][c][r];
        const double b4[4] = {1, 2, 3, 4}, b3[3] = {1, 2, 3}, b2[2] = {1, 2};
        double x4[4], x3[3], x2[2];
        solve(a4, 4, b4, x4), solve(a3, 3, b3, x3), solve(a2, 2, b2, x2);
        for (int c = 0; c < 4; ++c) check_f("inverse4*v", l, s.outf(0, l, c), x4[c], 2e-5);
        check_f("det4", l, s.outf(1, l, 0), det(a4, 4), 2e-5);
        check_f("det3", l, s.outf(1, l, 1), det(a3, 3), 2e-5);
        check_f("det2", l, s.outf(1, l, 2), det(a2, 2), 2e-5);
        check_f("transpose*v", l, s.outf(1, l, 3), M[l][1][0] - M[l][1][1] + 2 * M[l][1][2] + 0.5 * M[l][1][3], 2e-6);
        for (int c = 0; c < 3; ++c) check_f("inverse3*v", l, s.outf(2, l, c), x3[c], 2e-5);
        check_f("inverse2*v", l, s.outf(2, l, 3), x2[1], 2e-5);
        for (int r = 0; r < 4; ++r) {
            double e = 0; // (M M^T)[col 2][row r] = sum_k M[k][r] * M[k][2]
            for (int k = 0; k < 4; ++k) e += M[l][k][r] * M[l][k][2];
            if (r < 3) e += M[l][0][r] * M[l][1][1];
            check_f("m*mT+outer", l, s.outf(3, l, r), e, 2e-6);
        }
    }
}

static void test_discard_deriv() {
    g_test = "discard_deriv";
    Shader s;
    if (!s.load(R"(#version 450
layout(location = 0) in vec4 v;
layout(location = 0) out vec4 o;
void main() {
    vec4 d = vec4(dFdx(v.x), dFdy(v.x), fwidth(v.y), dFdxFine(v.z) + dFdyCoarse(v.z));
    if (v.w < 0.0) discard;
    o = d;
})", Stage::kFragment))
        return;
    const float W[4] = {1, -1, 2, -3};
    for (uint32_t l = 0; l < 4; ++l) {
        const float x = static_cast<float>(l & 1), y = static_cast<float>(l >> 1);
        s.inf(0, l, 2 * x + 3 * y, -4 * x + 0.5f * y, x - y, W[l]);
    }
    const uint32_t done = s.run();
    check_u("discard mask", 0, done, 0x5);
    check_u("discard mask (tgsi)", 0, s.tmask, 0x5);
    if (!s.r.uses_discard) printf("FAIL discard: reflection\n"), ++g_fail;
    for (uint32_t lb = 0; lb < 8; lb += 2) {
        const uint32_t l = s.sel(lb);
        check_f("dFdx", l, s.outf(0, l, 0), 2, 1e-6);
        check_f("dFdy", l, s.outf(0, l, 1), 3, 1e-6);
        check_f("fwidth", l, s.outf(0, l, 2), 4.5, 1e-6);
        check_f("fine+coarse", l, s.outf(0, l, 3), 0, 1e-6);
    }
}

static void test_spec_and_vs() {
    g_test = "spec_vs";
    const char* src = R"(#version 450
layout(constant_id = 3) const int N = 3;
layout(constant_id = 4) const float SC = 2.0;
layout(constant_id = 5) const bool FLIP = false;
layout(location = 0) in vec4 pos;
layout(location = 2) in vec2 uv;
layout(location = 0) out vec4 col;
layout(location = 1) flat out int vid;
out gl_PerVertex { vec4 gl_Position; float gl_PointSize; float gl_ClipDistance[2]; };
float tab[N];
void main() {
    for (int i = 0; i < N; ++i) tab[i] = float(i) * SC;
    col = vec4(tab[N - 1], float(N), FLIP ? 1.0 : 0.0, uv.y);
    vid = gl_VertexIndex * 100 + gl_InstanceIndex;
    gl_Position = pos.wzyx;
    gl_PointSize = 3.0;
    gl_ClipDistance[0] = pos.x;
    gl_ClipDistance[1] = -pos.y;
})";
    for (int pass = 0; pass < 2; ++pass) {
        Shader s;
        SpirvOptions o;
        const SpecEntry se[3] = {{3, 0, 4}, {4, 4, 4}, {5, 8, 4}};
        uint32_t sd[3] = {5, fbits(0.5f), 1};
        if (pass) o.spec = se, o.spec_count = 3, o.spec_data = sd, o.spec_size = sizeof sd;
        if (!s.load(src, Stage::kVertex, &o)) return;
        for (uint32_t l = 0; l < 4; ++l) {
            s.inf(0, l, 1.0f + l, 2.0f, 3.0f, 4.0f);
            s.inf(2, l, 0.0f, 0.5f * l);
            const uint32_t vi[4] = {l + 7, 0, 0, 0}, ii[4] = {2, 0, 0, 0};
            s.in(Sem::kVertexId, 0, l, vi);
            s.in(Sem::kInstanceId, 0, l, ii);
        }
        s.run(false);
        const int n = pass ? 5 : 3;
        const double sc = pass ? 0.5 : 2.0;
        for (uint32_t lb = 0; lb < 8; ++lb) {
            const uint32_t l = s.sel(lb);
            check_f("col.x", l, bitsf(s.out(0, l, 0, Sem::kGeneric)), (n - 1) * sc, 0);
            check_f("col.y", l, bitsf(s.out(0, l, 1, Sem::kGeneric)), n, 0);
            check_f("col.z", l, bitsf(s.out(0, l, 2, Sem::kGeneric)), pass ? 1 : 0, 0);
            check_f("col.w", l, bitsf(s.out(0, l, 3, Sem::kGeneric)), 0.5 * l, 0);
            check_u("vid", l, s.out(1, l, 0, Sem::kGeneric), (l + 7) * 100 + 2);
            check_f("pos.x", l, bitsf(s.out(0, l, 0, Sem::kPosition)), 4, 0);
            check_f("pos.w", l, bitsf(s.out(0, l, 3, Sem::kPosition)), 1.0 + l, 0);
            check_f("psize", l, bitsf(s.out(0, l, 0, Sem::kPointSize)), 3, 0);
            check_f("clip0", l, bitsf(s.out(0, l, 0, Sem::kClipDist)), 1.0 + l, 0);
            check_f("clip1", l, bitsf(s.out(0, l, 1, Sem::kClipDist)), -2, 0);
        }
    }
}

// Canonical echo values (see ir_echo) for a GLSL-level texture call.
struct Canon {
    double a[5] = {0, 0, 0, 0, 0};
    int control = 0;
    double dx = 0, dy = 0;
    bool shadow = false;
    uint8_t tgsi_skip = 0; // components tgsi_exec leaves undefined (see test_textures)
    int unit = 0;          // added as 64 * unit to .z of non-shadow fetches
    double get(int c) const {
        if (shadow) return a[0] + 4 * a[1] + 16 * a[2] + 64 * a[3] + 256 * a[4] + 1024 * control;
        if (c == 2) return a[2] + 64 * unit;
        return c < 3 ? a[c] : a[3] + 16 * a[4] + 256 * control + 4096 * dx + 65536 * dy;
    }
};

static Canon cn(std::initializer_list<double> co, int ref_at = -1, double ref = 0, int control = 0, double lod = 0) {
    Canon c;
    int k = 0;
    for (double v : co) c.a[k++] = v;
    if (ref_at >= 0) c.a[ref_at] = ref, c.shadow = true;
    c.control = control, c.a[4] = lod;
    return c;
}

static void test_textures() {
    g_test = "textures";
    const char* decl = R"(#version 450
layout(location = 0) in vec4 tc;
layout(set = 0, binding = 0) uniform sampler1D t1;
layout(set = 0, binding = 1) uniform sampler2D t2;
layout(set = 0, binding = 2) uniform sampler3D t3;
layout(set = 0, binding = 3) uniform samplerCube tcu;
layout(set = 0, binding = 4) uniform sampler2DArray ta;
layout(set = 0, binding = 5) uniform sampler2DShadow ts;
layout(set = 0, binding = 6) uniform samplerCubeShadow tcs;
layout(set = 0, binding = 7) uniform sampler2DArrayShadow tas;
layout(set = 0, binding = 8) uniform samplerCubeArray tca;
layout(set = 0, binding = 9) uniform sampler1DArray t1a;
layout(set = 0, binding = 10) uniform sampler1DShadow t1s;
layout(set = 1, binding = 0) uniform texture2D simg;
layout(set = 1, binding = 1) uniform sampler ssmp;
layout(location = 0) out vec4 o0;
layout(location = 1) out vec4 o1;
layout(location = 2) out vec4 o2;
layout(location = 3) out vec4 o3;
layout(location = 4) out vec4 o4;
layout(location = 5) out vec4 o5;
layout(location = 6) out vec4 o6;
layout(location = 7) out vec4 o7;
)";
    const char* bodies[4] = {
        R"(void main() {
    o0 = texture(t1, tc.x);
    o1 = texture(t2, tc.xy, 0.5);
    o2 = texture(t3, tc.xyz);
    o3 = texture(tcu, tc.xyz);
    o4 = texture(ta, tc.xyz);
    o5 = vec4(texture(ts, tc.xyz));
    o6 = vec4(texture(tcs, tc));
    o7 = texture(tca, tc);
})",
        R"(void main() {
    o0 = textureLod(t2, tc.xy, 2.0);
    o1 = textureGrad(t2, tc.xy, vec2(0.25, 0.0), vec2(0.5, 0.0));
    o2 = textureProj(t2, tc.xyz);
    o3 = textureProj(t2, tc);
    o4 = textureProjLod(t2, tc.xyz, 1.0);
    o5 = textureOffset(t2, tc.xy, ivec2(1, -1));
    o6 = vec4(texture(tas, tc));
    o7 = texture(t1a, tc.xy);
})",
        R"(void main() {
    o0 = texelFetch(t2, ivec2(tc.xy * 4.0), 1);
    o1 = texelFetchOffset(t2, ivec2(tc.zw * 4.0), 0, ivec2(2, -1));
    o2 = vec4(textureSize(t2, 0), textureSize(ta, 1).z, textureQueryLevels(t3));
    o3 = vec4(textureSize(tcu, 0), textureSize(t1, 2), 0.0);
    o4 = vec4(textureProj(ts, tc));
    o5 = vec4(textureLod(ts, tc.xyz, 0.0));
    o6 = texture(tca, tc, 0.75);
    o7 = textureLod(tca, tc, 1.5);
})",
        R"(void main() {
    o0 = vec4(texture(t1s, tc.xyz));
    o1 = vec4(texture(tcs, tc, 0.25));
    o2 = texture(sampler2D(simg, ssmp), tc.yx);
    o3 = vec4(textureProj(t1s, tc));
    o4 = texture(t1a, tc.xy, -0.5);
    o5 = textureLod(t3, tc.zyx, 0.5);
    o6 = vec4(textureSize(t1a, 3), textureSize(tas, 0));
    o7 = vec4(textureGrad(ts, tc.xyz, vec2(0.25, 0.0), vec2(0.0, 0.0)));
})"};
    for (int sh = 0; sh < 4; ++sh) {
        Shader s;
        if (!s.load(std::string(decl) + bodies[sh], Stage::kFragment)) continue;
        float T[4][4];
        for (uint32_t l = 0; l < 4; ++l) {
            T[l][0] = 0.25f + 0.25f * l, T[l][1] = 0.5f, T[l][2] = 0.75f - 0.25f * (l & 1), T[l][3] = 1.5f + 0.25f * l;
            s.inf(0, l, T[l][0], T[l][1], T[l][2], T[l][3]);
        }
        s.run();
        for (uint32_t lb = 0; lb < 8; ++lb) {
            const uint32_t l = s.sel(lb);
            const double x = T[l][0], y = T[l][1], z = T[l][2], w = T[l][3];
            Canon e[8];
            if (sh == 0) {
                e[0] = cn({x}), e[1] = cn({x, y}, -1, 0, 1, 0.5), e[2] = cn({x, y, z}), e[3] = cn({x, y, z}), e[4] = cn({x, y, z});
                e[5] = cn({x, y}, 2, z), e[6] = cn({x, y, z}, 3, w), e[7] = cn({x, y, z, w});
            } else if (sh == 1) {
                e[0] = cn({x, y}, -1, 0, 2, 2.0);
                e[1] = cn({x, y}), e[1].control = 4, e[1].dx = 0.25, e[1].dy = 0.5;
                e[2] = cn({x / z, y / z}), e[3] = cn({x / w, y / w}), e[4] = cn({x / z, y / z}, -1, 0, 2, 1.0);
                e[5] = cn({x + 1.0 / 10, y - 1.0 / 20});
                e[6] = cn({x, y, z}, 3, w), e[7] = cn({x, y});
            } else if (sh == 2) {
                e[0] = cn({double(int(x * 4)), double(int(y * 4)), 0, 1});
                e[1] = cn({double(int(z * 4) + 2), double(int(w * 4) - 1), 0, 0});
                e[0].tgsi_skip = e[1].tgsi_skip = 4; // exec_txf passes an uninitialized k for 2D targets
                e[2] = cn({10, 20, 31, 7}), e[3] = cn({10, 20, 12, 0});
                e[4] = cn({x / w, y / w}, 2, z / w), e[5] = cn({x, y}, 2, z, 2, 0.0);
                e[6] = cn({x, y, z, w}, -1, 0, 1, 0.75), e[7] = cn({x, y, z, w}, -1, 0, 2, 1.5);
            } else {
                e[0] = cn({x}, 2, z), e[1] = cn({x, y, z}, 3, w, 1, 0.25), e[2] = cn({y, x}), e[3] = cn({x / w}, 2, z / w);
                e[4] = cn({x, y}, -1, 0, 1, -0.5), e[5] = cn({z, y, x}, -1, 0, 2, 0.5);
                e[6] = cn({13, 23, 10, 20}), e[7] = cn({x, y}, 2, z), e[7].control = 4, e[7].dx = 0.25;
                e[7].tgsi_skip = 0xf; // exec_txd forwards the unused src0.w as c0 for SHADOW2D
            }
            // Image binding sampled by each output (set 1 = separate image + sampler), -1: size query.
            static const int kBind[4][8] = {{0, 1, 2, 3, 4, 5, 6, 8}, {1, 1, 1, 1, 1, 1, 7, 9}, {1, 1, -1, -1, 5, 5, 8, 8},
                                            {10, 6, 100, 10, 9, 2, -1, 5}};
            for (int o = 0; o < 8; ++o) {
                const int bnd = kBind[sh][o];
                if (bnd < 0) continue;
                const uint32_t set = bnd >= 100 ? 1 : 0, b = bnd >= 100 ? bnd - 100 : bnd;
                e[o].unit = -1;
                for (const TexBinding& tb : s.r.textures)
                    if (tb.image_set == set && tb.image_binding == b) e[o].unit = tb.unit;
                if (e[o].unit < 0) printf("FAIL textures: no reflection for set %u binding %u\n", set, b), ++g_fail, e[o].unit = 0;
            }
            for (int o = 0; o < 8; ++o)
                for (int c = 0; c < 4; ++c) {
                    if (s.be && (e[o].tgsi_skip & (1u << c))) continue;
                    char what[48];
                    snprintf(what, sizeof what, "shader %d o%d.%c", sh, o, "xyzw"[c]);
                    check_f(what, l, s.outf(o, l, c), e[o].get(c), 2e-6);
                }
        }
    }
}

static void test_io() {
    g_test = "io_vs";
    {
        Shader s;
        if (!s.load(R"(#version 450
layout(location = 0) in vec3 pos;
layout(location = 1) in mat4 xf;
layout(location = 5) in ivec2 ids;
layout(location = 0) out Block { vec4 a; flat int id; vec2 np; vec3 arr[2]; } vo;
layout(location = 6) out float scal[3];
void main() {
    vec4 wp = xf * vec4(pos, 1.0);
    vo.a = wp;
    vo.id = ids.x * 10 + ids.y;
    vo.np = pos.zy;
    vo.arr[0] = pos;
    vo.arr[ids.y & 1] += vec3(100.0);
    for (int i = 0; i < 3; ++i) scal[i] = float(i + ids.x);
    gl_Position = wp;
    if (ids.x == 3) return;
    gl_Position.y = -gl_Position.y;
})", Stage::kVertex))
            return;
        for (uint32_t l = 0; l < 4; ++l) {
            s.inf(0, l, 1.0f + l, 2.0f, 3.0f);
            for (uint32_t c = 0; c < 4; ++c) s.inf(1 + c, l, c == 0 ? 2.0f : 0.0f, c == 1 ? 3.0f : 0.0f, c == 2 ? 4.0f : 0.0f, c == 3 ? 1.0f : 0.5f * c);
            s.ini(5, l, l + 1, l);
        }
        s.run(false);
        for (uint32_t lb = 0; lb < 8; ++lb) {
            const uint32_t l = s.sel(lb);
            const double px = 1.0 + l, py = 2, pz = 3;
            const double wp[4] = {2 * px, 3 * py, 4 * pz, 0.5 * py + 1.0 * pz + 1};
            for (int c = 0; c < 4; ++c) check_f("a", l, bitsf(s.out(0, l, c, Sem::kGeneric)), wp[c], 1e-7);
            check_u("id", l, s.out(1, l, 0, Sem::kGeneric), (l + 1) * 10 + l);
            check_f("np.x", l, bitsf(s.out(2, l, 0, Sem::kGeneric)), pz, 0);
            check_f("np.y", l, bitsf(s.out(2, l, 1, Sem::kGeneric)), py, 0);
            const double add0 = (l & 1) ? 0 : 100, add1 = (l & 1) ? 100 : 0;
            check_f("arr[0].x", l, bitsf(s.out(3, l, 0, Sem::kGeneric)), px + add0, 0);
            check_f("arr[1].y", l, bitsf(s.out(4, l, 1, Sem::kGeneric)), add1, 0);
            for (int i = 0; i < 3; ++i) check_f("scal", l, bitsf(s.out(6 + i, l, 0, Sem::kGeneric)), i + l + 1.0, 0);
            check_f("pos.y", l, bitsf(s.out(0, l, 1, Sem::kPosition)), l + 1 == 3 ? wp[1] : -wp[1], 0);
        }
    }
    g_test = "io_fs";
    Shader s;
    if (!s.load(R"(#version 450
layout(location = 0) in Block { vec4 a; flat int id; vec2 np; vec3 arr[2]; } vi;
layout(location = 6) in float scal[3];
layout(set = 0, binding = 0) uniform sampler2D texs[4];
layout(set = 0, binding = 1) uniform UB { int which; } ub;
layout(location = 0) out vec4 o0;
layout(location = 1) out vec4 o1;
void kill_if(float v) { if (v < 0.0) discard; }
void main() {
    kill_if(vi.a.w);
    o0 = texture(texs[ub.which], vi.np);
    o1 = vec4(vi.arr[vi.id & 1], scal[vi.id % 3]);
    if (vi.id == 2) { o1.w = 42.0; return; }
    o1.w += 1000.0;
})", Stage::kFragment))
        return;
    for (int which = 0; which < 6; which += 5) {
        const int32_t ub[1] = {which == 0 ? 2 : 5};
        s.ubo(0, 1, ub, 4);
        for (uint32_t l = 0; l < 4; ++l) {
            s.inf(0, l, 0, 0, 0, l == 3 ? -1.0f : 1.0f);
            s.ini(1, l, l);
            s.inf(2, l, 0.25f * l, 0.5f);
            s.inf(3, l, 1.0f + l, 2.0f, 3.0f);
            s.inf(4, l, 10.0f + l, 20.0f, 30.0f);
            for (int i = 0; i < 3; ++i) s.inf(6 + i, l, 100.0f * i + l);
        }
        const uint32_t done = s.run();
        check_u("kill mask", 0, done, 0x7);
        check_u("kill mask (tgsi)", 0, s.tmask, 0x7);
        int unit = -1;
        for (const TexBinding& tb : s.r.textures)
            if (tb.image_binding == 0 && tb.image_index == 2) unit = tb.unit;
        if (unit < 0) printf("FAIL io_fs: no reflection for texs[2]\n"), ++g_fail;
        for (uint32_t lb = 0; lb < 8; ++lb) {
            const uint32_t l = s.sel(lb);
            if (l == 3) continue;
            const bool in_range = ub[0] < 4;
            check_f("texs[which].x", l, s.outf(0, l, 0), in_range ? 0.25 * l : 0, 0);
            check_f("texs[which].z", l, s.outf(0, l, 2), in_range ? 64.0 * unit : 0, 0);
            const double* arr = nullptr;
            const double a0[3] = {1.0 + l, 2, 3}, a1[3] = {10.0 + l, 20, 30};
            arr = (l & 1) ? a1 : a0;
            for (int c = 0; c < 3; ++c) check_f("arr[id&1]", l, s.outf(1, l, c), arr[c], 0);
            check_f("scal[id%3]+ret", l, s.outf(1, l, 3), l == 2 ? 42.0 : 100.0 * (l % 3) + l + 1000.0, 0);
        }
    }
}

int main() {
    if (system("mkdir -p objs/host/spirv-test/work") != 0) return 1;
    for (g_variant = 0; g_variant < 3; ++g_variant) {
        test_float_math();
        test_int_ops();
        test_control_flow();
        test_buffers();
        test_matrix();
        test_discard_deriv();
        test_spec_and_vs();
        test_textures();
        test_io();
    }
    printf("%d checks, %d failures\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
