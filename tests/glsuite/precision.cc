// Precision of the functions of GLSL against section 4.7.1 of GLSL 4.60, and doubles against those of the CPU
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "gl4.h"
#include "gltest.h"
#include "libc/math.h"
#include "libc/stdlib.h"

using namespace gltest;

namespace {

constexpr double kMinNormal = 0x1p-126, kLn2 = 0.693147180559945309417;

struct Random {
    uint32_t s = 2463534242u;
    uint32_t next() { return s ^= s << 13, s ^= s >> 17, s ^= s << 5; }
    float unit() { return static_cast<float>(next() >> 8) * 0x1p-24f; }
};

float from_bits(uint32_t u) {
    float f;
    memcpy(&f, &u, 4);
    return f;
}
uint32_t bits_of(float f) {
    uint32_t u;
    memcpy(&u, &f, 4);
    return u;
}
// Doubles in buffers have the low word first, whatever the byte order of the CPU
struct Words {
    uint32_t low, high;
};
Words split(double x) {
    uint64_t u;
    memcpy(&u, &x, 8);
    return {static_cast<uint32_t>(u), static_cast<uint32_t>(u >> 32)};
}
double join(Words w) {
    const uint64_t u = uint64_t{w.high} << 32 | w.low;
    double x;
    memcpy(&x, &u, 8);
    return x;
}
double magnitude(double x) { return x < 0 ? -x : x; }
// Distance of the numbers with `bits` bits of fraction around x
double ulp(double x, int bits = 23) {
    int e = 0;
    frexp(x, &e);
    return ldexp(1.0, e - 1 - bits);
}

// References of their own: the functions of libc may be those that the software pipe computes with
double log2_of(double x) {
    int e = 0;
    double m = frexp(x, &e);
    if (m < 0.70710678) m *= 2, --e;
    const double t = (m - 1) / (m + 1), t2 = t * t;
    double sum = 0;
    for (int k = 27; k > 0; k -= 2) sum = sum * t2 + 1.0 / k;
    return e + 2 * t * sum / kLn2;
}
double exp2_of(double x) {
    const int n = static_cast<int>(x < 0 ? x - 0.5 : x + 0.5);
    const double r = (x - n) * kLn2;
    double sum = 1;
    for (int k = 16; k > 0; --k) sum = sum * r / k + 1;
    return ldexp(sum, n);
}

struct Pair {
    float x, y;
};
float any(Random& r, uint32_t low = 1, uint32_t high = 254) { // positive, all exponents and the ends of the mantissas
    const uint32_t k = r.next(), edge = k % 16, m = edge == 0 ? 0 : edge == 1 ? 0x7fffff : edge == 2 ? 1 : r.next() >> 9;
    return from_bits((low + (k >> 8) % (high - low + 1)) << 23 | m);
}
float around(Random& r, float x) { return from_bits(bits_of(x) + r.next() % 1025 - 512); }
float between(Random& r, float a, float b) { return a + (b - a) * r.unit(); }
Pair quotient(Random& r) {
    const float b = any(r, 1, 252);
    return {r.next() & 1 ? any(r) : -any(r), r.next() & 1 ? b : -b};
}
Pair positive(Random& r) { return {any(r), 0}; }
Pair log_inside(Random& r) { // [0.5, 2]
    static const float edge[4] = {0.5f, 1.0f, 2.0f, 1.0f};
    const uint32_t k = r.next();
    const float x = k % 4 == 0 ? around(r, edge[k >> 8 & 3]) : k % 4 == 1 ? between(r, 0.96875f, 1.03125f) : any(r, 126, 127);
    return {x < 0.5f ? 0.5f : x > 2.0f ? 2.0f : x, 0};
}
Pair log_outside(Random& r) {
    const uint32_t k = r.next();
    float x = k % 4 == 0 ? around(r, k & 256 ? 0.5f : 2.0f) : k % 4 == 1 ? any(r, k & 256 ? 125 : 128, k & 256 ? 125 : 128) : any(r);
    if (x >= 0.5f && x <= 2.0f) x = x < 1.0f ? x * 0.25f : x * 4.0f;
    return {x, 0};
}
Pair exponent(Random& r) {
    const uint32_t k = r.next();
    const float whole = static_cast<float>(static_cast<int>(k >> 8 & 127) - 63);
    const float x = k % 4 == 0 ? around(r, whole ? whole : 1.0f) : k % 4 == 1 ? between(r, -1, 1) : between(r, -125.9f, 127.9f);
    return {x, 0};
}
Pair natural_exponent(Random& r) { return {r.next() & 1 ? between(r, -1, 1) : between(r, -87.0f, 88.5f), 0}; }
Pair power(Random& r) {
    const float x = r.next() & 1 ? any(r) : between(r, 0.25f, 4.0f), l = static_cast<float>(log2_of(x));
    const float y = magnitude(l) < 1e-3 ? between(r, -100, 100) : between(r, -125, 125) / l;
    return {x, y};
}

// The result and how far off it may be
struct Want {
    double value, allowed;
};
double log_error(double x, double value) { return x >= 0.5 && x <= 2 ? 0x1p-21 : 3 * ulp(value); }
Want want_div(double x, double y) { return {x / y, 2.5 * ulp(x / y)}; }
Want want_rcp(double x, double) { return {1 / x, 2.5 * ulp(1 / x)}; }
Want want_rsq(double x, double) { return {1 / sqrt(x), 2 * ulp(1 / sqrt(x))}; }
Want want_sqrt(double x, double) { return {sqrt(x), 2.5 * ulp(sqrt(x)) + sqrt(x) * 0x1.00001p-22}; } // 1.0 / inversesqrt(x)
Want want_log2(double x, double) { return {log2_of(x), log_error(x, log2_of(x))}; }
Want want_log(double x, double) { return {log2_of(x) * kLn2, log_error(x, log2_of(x) * kLn2)}; }
Want want_exp2(double x, double) { return {exp2_of(x), (3 + 2 * magnitude(x)) * ulp(exp2_of(x))}; }
Want want_exp(double x, double) { return {exp2_of(x / kLn2), (3 + 2 * magnitude(x)) * ulp(exp2_of(x / kLn2))}; }
Want want_pow(double x, double y) { // exp2(y * log2(x)), the product within one ulp
    const double l = log2_of(x), p = y * l, off = magnitude(y) * log_error(x, l) + ulp(p), v = exp2_of(p);
    return {v, v * (exp2_of(off) - 1) + (3 + 2 * (magnitude(p) + off)) * ulp(v) * exp2_of(off)};
}

struct Function {
    const char* name;
    const char* code;
    Pair (*input)(Random&);
    Want (*want)(double, double);
    bool absolute; // the limit is not in ulp
};
const Function kFunctions[] = {
    {"x / y", "x / y", quotient, want_div, false},
    {"1.0 / x", "1.0 / x", [](Random& r) { return Pair{any(r, 1, 252), 0}; }, want_rcp, false},
    {"inversesqrt", "inversesqrt(x)", positive, want_rsq, false},
    {"sqrt", "sqrt(x)", positive, want_sqrt, false},
    {"log2 in [0.5, 2]", "log2(x)", log_inside, want_log2, true},
    {"log2 outside", "log2(x)", log_outside, want_log2, false},
    {"log in [0.5, 2]", "log(x)", log_inside, want_log, true},
    {"log outside", "log(x)", log_outside, want_log, false},
    {"exp2", "exp2(x)", exponent, want_exp2, false},
    {"exp", "exp(x)", natural_exponent, want_exp, false},
    {"pow", "pow(x, y)", power, want_pow, false},
};

// Draws n points with the attributes a and b, 16 bytes apart in `in`, and captures the outputs `names` into `got`
bool capture(const char* vs, const char* head, const char* const* names, int count, const void* in, GLint size, GLenum type, GLsizei stride, int attribs,
             GLsizei n, void* got, GLsizeiptr bytes) {
    const GLuint p = glCreateProgram();
    attach(p, GL_VERTEX_SHADER, vs, head);
    for (int i = 0; i < attribs; ++i) glBindAttribLocation(p, static_cast<GLuint>(i), i ? "b" : "a");
    glTransformFeedbackVaryings(p, count, names, GL_INTERLEAVED_ATTRIBS), link(p);
    GLuint b[2], q, made = 0;
    glGenBuffers(2, b), glGenQueries(1, &q);
    glBindBuffer(GL_ARRAY_BUFFER, b[0]), glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(n) * stride, in, GL_STATIC_DRAW);
    for (int i = 0; i < attribs; ++i) {
        const void* const at = reinterpret_cast<const void*>(static_cast<uintptr_t>(i) * 16);
        if (type == GL_FLOAT) glVertexAttribPointer(static_cast<GLuint>(i), size, type, GL_FALSE, stride, at);
        else glVertexAttribIPointer(static_cast<GLuint>(i), size, type, stride, at);
        glEnableVertexAttribArray(static_cast<GLuint>(i));
    }
    glBindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER, 0, b[1]), glBufferData(GL_TRANSFORM_FEEDBACK_BUFFER, bytes, nullptr, GL_DYNAMIC_COPY);
    glEnable(GL_RASTERIZER_DISCARD), glUseProgram(p), glBeginQuery(GL_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN, q);
    glBeginTransformFeedback(GL_POINTS), glDrawArrays(GL_POINTS, 0, n), glEndTransformFeedback();
    glEndQuery(GL_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN), glDisable(GL_RASTERIZER_DISCARD);
    glGetQueryObjectuiv(q, GL_QUERY_RESULT, &made);
    glGetBufferSubData(GL_TRANSFORM_FEEDBACK_BUFFER, 0, bytes, got);
    for (int i = 0; i < attribs; ++i) glDisableVertexAttribArray(static_cast<GLuint>(i));
    glBindBuffer(GL_ARRAY_BUFFER, 0), glBindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER, 0, 0);
    glDeleteBuffers(2, b), glDeleteQueries(1, &q), glDeleteProgram(p);
    if (made != static_cast<GLuint>(n)) printf("  %u of %d points captured\n", made, static_cast<int>(n)), g_ok = false;
    return g_ok;
}

void function(const Function& f, int batches) {
    constexpr GLsizei kBatch = 16384;
    Pair* const in = static_cast<Pair*>(malloc(sizeof(Pair) * kBatch));
    float* const got = static_cast<float*>(malloc(4 * kBatch));
    if (!in || !got) return free(in), free(got), printf("  no memory\n"), void(g_ok = false);
    char vs[256];
    snprintf(vs, sizeof vs, "#version 150\nin vec2 a; out float o; void main() { float x = a.x, y = a.y; o = %s; gl_Position = vec4(0); }", f.code);
    const char* const name = "o";
    Random r;
    double worst = -1, error = 0, unit = 1;
    Pair at = {0, 0};
    unsigned beyond = 0;
    for (int b = 0; b < batches && g_ok; ++b) {
        for (GLsizei i = 0; i < kBatch; ++i) {
            double v;
            do in[i] = f.input(r), v = magnitude(f.want(in[i].x, in[i].y).value);
            while (!f.absolute && !(v >= 2 * kMinNormal && v < 0x1.fp127)); // no denormal results, which may be 0
        }
        if (!capture(vs, "", &name, 1, in, 2, GL_FLOAT, sizeof(Pair), 1, kBatch, got, 4 * kBatch)) break;
        for (GLsizei i = 0; i < kBatch; ++i) {
            const Want w = f.want(in[i].x, in[i].y);
            const double e = magnitude(static_cast<double>(got[i]) - w.value), part = e / w.allowed;
            if (!(part <= 1) && !beyond++)
                printf("  %s of %x, %x is %x, not %x\n", f.name, bits_of(in[i].x), bits_of(in[i].y), bits_of(got[i]), bits_of(static_cast<float>(w.value)));
            if (!(part <= worst)) worst = part, error = e, unit = f.absolute ? 0x1p-21 : ulp(w.value), at = in[i];
        }
    }
    printf("  %-16s error closest to its limit: %.3f %s of %.3f, at %.9g, %.9g\n", f.name, error / unit, f.absolute ? "* 2^-21" : "ulp", error / worst / unit,
           static_cast<double>(at.x), static_cast<double>(at.y));
    if (beyond) printf("  %s: %u of %d results beyond the limit\n", f.name, beyond, batches * static_cast<int>(kBatch)), g_ok = false;
    free(in), free(got);
}

#define FP64_HEAD "#version 150\n#extension GL_ARB_gpu_shader_fp64 : require\n"

// Operations on doubles that the CPU computes, too
void doubles() {
    constexpr GLsizei kPoints = 4096;
    constexpr int kOps = 6;
    struct In {
        Words a[2], b[2];
    };
    In* const in = static_cast<In*>(malloc(sizeof(In) * kPoints));
    Words(*const got)[kOps] = static_cast<Words(*)[kOps]>(malloc(sizeof(Words) * kOps * kPoints));
    if (!in || !got) return free(in), free(got), printf("  no memory\n"), void(g_ok = false);
    Random r;
    for (GLsizei i = 0; i < kPoints; ++i)
        for (int c = 0; c < 4; ++c) {
            const double m = 1 + static_cast<double>(r.next() >> 4) * 0x1p-28 + static_cast<double>(r.next() >> 8) * 0x1p-52;
            const int e = static_cast<int>(r.next() % (i % 2 ? 900 : 8)) - (i % 2 ? 450 : 4); // half of them of similar size
            (c < 2 ? in[i].a : in[i].b)[c & 1] = split(ldexp(r.next() & 1 ? m : -m, e));
        }
    const char* const names[kOps] = {"sum", "product", "quotient", "root", "inverted", "joined"};
    const bool ok = capture("in uvec4 a, b; flat out uvec2 sum, product, quotient, root, inverted, joined;\n"
                            "void main() { dvec2 x = dvec2(packDouble2x32(a.xy), packDouble2x32(a.zw)), y = dvec2(packDouble2x32(b.xy), packDouble2x32(b.zw));\n"
                            "  sum = unpackDouble2x32(x.x + y.x); product = unpackDouble2x32(x.y * y.y); quotient = unpackDouble2x32(x.x / y.y);\n"
                            "  root = unpackDouble2x32(sqrt(abs(x.y))); inverted = unpackDouble2x32(inversesqrt(abs(y.x)));\n"
                            "  dvec2 s = mix(x, y, greaterThan(x, y)); joined = unpackDouble2x32(max(s.x, s.y) - x.x); gl_Position = vec4(0); }",
                            FP64_HEAD, names, kOps, in, 4, GL_UNSIGNED_INT, sizeof(In), 2, kPoints, got, static_cast<GLsizeiptr>(sizeof(Words)) * kOps * kPoints);
    static const double limit[kOps] = {1, 1, 2.5, 4.5, 2, 1}; // ulp, as for floats
    for (int k = 0; k < kOps && ok; ++k) {
        double worst = 0;
        int bad = 0;
        for (GLsizei i = 0; i < kPoints; ++i) {
            const double x = join(in[i].a[0]), y = join(in[i].b[0]), x1 = join(in[i].a[1]), y1 = join(in[i].b[1]), v = join(got[i][k]);
            const double s0 = x > y ? y : x, s1 = x1 > y1 ? y1 : x1;
            const double want = k == 0 ? x + y : k == 1 ? x1 * y1 : k == 2 ? x / y1 : k == 3 ? sqrt(magnitude(x1)) : k == 4 ? 1 / sqrt(magnitude(y)) : (s0 > s1 ? s0 : s1) - x;
            const double e = want == v ? 0 : magnitude(v - want) / ulp(want, 52);
            if (!(e <= limit[k]) && ++bad <= 2) printf("  %s %d: %.17g, not %.17g\n", names[k], static_cast<int>(i), v, want);
            if (!(e <= worst)) worst = e;
        }
        printf("  %-16s largest difference %.3f ulp of %.1f allowed\n", names[k], worst, limit[k]);
        if (bad) printf("  %s: %d of %d differ\n", names[k], bad, static_cast<int>(kPoints)), g_ok = false;
    }
    free(in), free(got);

    // matrices and loops in fragment shaders, with uniforms
    const GLuint p = program(kVs, FP64_HEAD "uniform dmat4 m; uniform dvec4 v; uniform double tiny; out vec4 o;\n"
                                            "void main() { dvec4 w = m * v; dmat4 one = inverse(m) * m - dmat4(1); double e = 0;\n"
                                            "  for (int i = 0; i < 4; ++i) e = max(e, max(max(abs(one[i].x), abs(one[i].y)), max(abs(one[i].z), abs(one[i].w))));\n"
                                            "  double s = 1; for (int i = 0; i < int(gl_FragCoord.x); ++i) s += tiny;\n"
                                            "  o = vec4(w == dvec4(3.25, 2.5, 3.5, 3.25) ? 1 : 0, e < 1e-13lf ? 1 : 0, float((s - 1) / tiny) / 32, 1); }");
    const GLdouble m[16] = {2, 1, 0, 0.5, 0, 3, 1, 0, 1, 0, 4, 1, 0.25, 0, 0, 1}, v[4] = {1, 0.5, 0.75, 2};
    glUseProgram(p), glUniformMatrix4dv(glGetUniformLocation(p, "m"), 1, GL_FALSE, m), glUniform4dv(glGetUniformLocation(p, "v"), 1, v);
    glUniform1d(glGetUniformLocation(p, "tiny"), 0x1p-40);
    clear(), draw(), read();
    for (int x = 0; x < kN; x += 5) expect(x, x ^ 7, 1, 1, static_cast<float>(x) / 32);
    glDeleteProgram(p);
}

} // namespace

void precision_tests(void (*check)(const char* name, bool ok), bool (*skip)(const char* name, const char* why), int batches) {
    GLint major = 0, minor = 0, vp[4];
    glGetIntegerv(GL_MAJOR_VERSION, &major), glGetIntegerv(GL_MINOR_VERSION, &minor), glGetIntegerv(GL_VIEWPORT, vp);
    const bool gl32 = major * 10 + minor >= 32;
    GLuint vao, fb, tex;
    auto run = [&](const char* name, bool present, auto&& test) {
        if (skip(name, !gl32 ? "no OpenGL 3.2" : !present ? "no such extension" : nullptr)) return;
        g_ok = true;
        glGenVertexArrays(1, &vao), glBindVertexArray(vao);
        glGenTextures(1, &tex), glBindTexture(GL_TEXTURE_2D, tex), glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, kN, kN, 0, GL_RGBA, GL_FLOAT, nullptr);
        glGenFramebuffers(1, &fb), glBindFramebuffer(GL_FRAMEBUFFER, fb), glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
        glViewport(0, 0, kN, kN);
        test();
        if (const GLenum e = glGetError()) printf("  error %x\n", e), g_ok = false;
        glUseProgram(0), glBindFramebuffer(GL_FRAMEBUFFER, 0), glBindVertexArray(0);
        glDeleteFramebuffers(1, &fb), glDeleteTextures(1, &tex), glDeleteVertexArrays(1, &vao);
        check(name, g_ok);
    };
    glPushAttrib(GL_ALL_ATTRIB_BITS);
    glDisable(GL_DEPTH_TEST), glDisable(GL_SCISSOR_TEST), glDisable(GL_BLEND), glDisable(GL_CULL_FACE), glDisable(GL_STENCIL_TEST);
    while (glGetError()) {}
    for (const Function& f : kFunctions) {
        char name[48];
        snprintf(name, sizeof name, "precision of %s", f.name);
        run(name, true, [&] { function(f, batches); });
    }
    run("GL_ARB_gpu_shader_fp64", gl32 && has("GL_ARB_gpu_shader_fp64"), doubles);
    glPopAttrib();
    glViewport(vp[0], vp[1], vp[2], vp[3]);
}
