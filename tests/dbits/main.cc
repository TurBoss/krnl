// Whether gl_FragCoord.z is the depth of the fixed function to the last bit, and how that rounds it: dbits
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "GL/gl.h"
#include "libc/stdio.h"
#include "libc/stdlib.h"
#include "libc/string.h"

namespace {

constexpr int kN = 256;

unsigned long long ull(uint64_t v) { return v; }

struct Format {
    const char* name;
    GLenum ifmt, fmt, type, att;
    uint32_t bits;
};
const Format kFmt[] = { // libGL stores 16 bits as 24
    {"depth24", GL_DEPTH24_STENCIL8, GL_DEPTH_STENCIL, GL_UNSIGNED_INT_24_8, GL_DEPTH_STENCIL_ATTACHMENT, 24},
    {"depth32f", GL_DEPTH_COMPONENT32F, GL_DEPTH_COMPONENT, GL_FLOAT, GL_DEPTH_ATTACHMENT, 32},
};
enum : uint32_t { kPlain, kOffset, kOffsetBack, kClamp, kClampOffset, kRange, kModes };
const char* const kMode[kModes] = {"plain", "offset 1.5, 3", "offset -1, -7", "clamp", "clamp and offset", "range 0.75-0.25"};
struct Size {
    const char* name;
    int px, rounds;
};
const Size kSize[] = {{"3 px", 4, 4}, {"8 px", 9, 6}, {"40 px", 42, 12}, {"256 px", 256, 24}, {"clipped", 0, 24}};

uint32_t g_seed = 1;
float rnd(float lo, float hi) {
    g_seed = g_seed * 1664525u + 1013904223u;
    return lo + (hi - lo) * static_cast<float>(g_seed >> 8) / 16777216.0f;
}

GLuint program(const char* fs, const char* defs) {
    static const char* const vs = "#version 330\nlayout(location = 0) in vec4 p; invariant gl_Position;\n"
                                  "void main() { gl_Position = p; }";
    const GLuint p = glCreateProgram();
    const char* text[2][2] = {{vs, ""}, {defs, fs}};
    for (int i = 0; i < 2; ++i) {
        const GLuint s = glCreateShader(i ? GL_FRAGMENT_SHADER : GL_VERTEX_SHADER);
        GLint ok = 0;
        char log[400] = "";
        glShaderSource(s, 2, text[i], nullptr), glCompileShader(s), glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
        if (!ok) glGetShaderInfoLog(s, sizeof log, nullptr, log), printf("dbits: compile: %s\n", log);
        glAttachShader(p, s), glDeleteShader(s);
    }
    GLint ok = 0;
    glLinkProgram(p), glGetProgramiv(p, GL_LINK_STATUS, &ok);
    return ok ? p : 0;
}

struct Shape {
    const char* name;
    GLenum prim;
    int n; // vertices
};
const Shape kShape[] = {{"", GL_TRIANGLES, 3}, {"lines, ", GL_LINES, 2}, {"points, ", GL_POINTS, 1}};
GLenum g_prim = GL_TRIANGLES;

// Shapes that do not overlap, each in a cell of its own; without a size one that reaches far out of the view
int shapes(GLfloat (*v)[4], const Size& s, bool deep, int n) {
    const int side = s.px ? kN / s.px : 1;
    const float cell = 2.0f * static_cast<float>(s.px) / kN;
    const float lo = n < 3 ? 2.0f / kN : 0, hi = cell - lo; // a pixel for the width of lines and points
    const float far = n == 1 ? 0.9f : 4.0f;                 // points outside the view are not drawn at all
    for (int i = 0; i < side * side * n; ++i) {
        const float x = static_cast<float>(i / n % side) * cell - 1, y = static_cast<float>(i / n / side) * cell - 1;
        const float w = rnd(0.5f, 4.0f);
        const float z = deep ? rnd(-2.0f, 2.0f) : s.px ? rnd(-1.0f, 1.0f) : rnd(-1.5f, 1.5f);
        v[i][0] = (s.px ? x + rnd(lo, hi) : rnd(-far, far)) * w;
        v[i][1] = (s.px ? y + rnd(lo, hi) : rnd(-far, far)) * w;
        v[i][2] = z * w, v[i][3] = w;
    }
    return side * side * n;
}

GLuint count(GLuint p, GLenum func, GLboolean write, GLuint q, int n) {
    GLuint got = 0;
    glUseProgram(p), glDepthFunc(func), glDepthMask(write);
    glBeginQuery(GL_SAMPLES_PASSED, q), glDrawArrays(g_prim, 0, n), glEndQuery(GL_SAMPLES_PASSED);
    glGetQueryObjectuiv(q, GL_QUERY_RESULT, &got);
    return got;
}

void clear() { glDepthMask(GL_TRUE), glClearDepth(0.5), glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT); }

uint32_t* texels(const Format& f) {
    auto* d = static_cast<uint32_t*>(calloc(kN * kN, 4));
    if (!d) return nullptr;
    glReadPixels(0, 0, kN, kN, f.fmt, f.type, d);
    for (int i = 0; f.bits == 24 && i < kN * kN; ++i) d[i] >>= 8;
    return d;
}

// How the fixed function rounds the depth that the shader sees: texels where a formula gives another number
bool rounding(const Format& f, GLuint color_fs, GLuint q) {
    static const char* const kName[] = {"floor(z * n + 0.5)", "half to even", "the first in 32 bit float", "floor(z * n)"};
    constexpr double n = 16777215.0;
    GLuint fb, rb[2];
    glGenFramebuffers(1, &fb), glBindFramebuffer(GL_FRAMEBUFFER, fb), glGenRenderbuffers(2, rb);
    for (int i = 0; i < 2; ++i) {
        glBindRenderbuffer(GL_RENDERBUFFER, rb[i]), glRenderbufferStorage(GL_RENDERBUFFER, i ? f.ifmt : GL_R32F, kN, kN);
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, i ? f.att : GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, rb[i]);
    }
    constexpr int kSide = kN / 4;
    static GLfloat v[kSide * kSide * 6][4];
    auto* z = static_cast<float*>(calloc(kN * kN, 4));
    uint64_t wrong[4] = {}, seen = 0, ties = 0;
    g_prim = GL_TRIANGLES, glClearColor(-1, 0, 0, 0);
    for (int r = 0; z && r < 16; ++r) {
        int m = 0;
        if (r < 8) m = shapes(v, kSize[r % 5], false, 3);
        for (int i = 0; r >= 8 && i < kSide * kSide; ++i) { // squares as near to the middle of two steps as floats get, one in it
            const double step = static_cast<double>(static_cast<uint32_t>(static_cast<double>(rnd(0, 1)) * n));
            const float at = i ? static_cast<float>((step + 0.5) / n) : 0.5f;
            for (int k = 0; k < 6; ++k, ++m) {
                const int cx = i % kSide + (k == 1 || k == 2 || k == 4), cy = i / kSide + (k == 2 || k == 4 || k == 5);
                v[m][0] = static_cast<float>(cx) * 2 / kSide - 1, v[m][1] = static_cast<float>(cy) * 2 / kSide - 1;
                v[m][2] = at * 2 - 1, v[m][3] = 1;
            }
        }
        glBufferData(GL_ARRAY_BUFFER, m * 16, v, GL_STREAM_DRAW);
        clear(), count(color_fs, GL_ALWAYS, GL_TRUE, q, m);
        glReadPixels(0, 0, kN, kN, GL_RED, GL_FLOAT, z);
        uint32_t* const d = texels(f);
        for (int i = 0; d && i < kN * kN; ++i) {
            if (z[i] < 0) continue;
            const double x = static_cast<double>(z[i]) * n; // exact
            const auto low = static_cast<uint32_t>(x);
            const double rest = x - low;
            const uint32_t is[4] = {static_cast<uint32_t>(x + 0.5), low + (rest > 0.5 || (rest == 0.5 && (low & 1))),
                                    static_cast<uint32_t>(z[i] * static_cast<float>(n) + 0.5f), low};
            ++seen, ties += rest == 0.5;
            for (int k = 0; k < 4; ++k) wrong[k] += is[k] != d[i];
        }
        free(d);
    }
    free(z);
    printf("%s rounding, %llu texels, %llu in the middle, differs from", f.name, ull(seen), ull(ties));
    for (int k = 0; k < 4; ++k) printf(" %s in %llu%s", kName[k], ull(wrong[k]), k < 3 ? "," : "\n");
    glBindFramebuffer(GL_FRAMEBUFFER, 0), glDeleteFramebuffers(1, &fb), glDeleteRenderbuffers(2, rb);
    return ties && wrong[3]; // rounding down has to differ
}

int run() {
    if (!glCreateContext()) return printf("dbits: no context\n"), 2;
    while (glGetError()) {}
    auto text = [](GLenum name) { return reinterpret_cast<const char*>(glGetString(name)); };
    printf("dbits: %s, OpenGL %s\n", text(GL_RENDERER), text(GL_VERSION));
    const char* const one = "#version 330\n#define SAMPLE 0\n";
    const char* const four = "#version 330\n#extension GL_ARB_sample_shading : require\n#define SAMPLE gl_SampleID\n";
    const char* const fixed_fs = "out vec4 o; void main() { o = vec4(1); }";
    const char* const depth_fs = "out vec4 o; void main() { o = vec4(float(SAMPLE)); gl_FragDepth = gl_FragCoord.z; }";
    const char* const off_fs = "uniform int bits; out vec4 o; void main() {\n"
                               "  o = vec4(float(SAMPLE)); float z = gl_FragCoord.z;\n"
                               "  gl_FragDepth = bits == 32 ? intBitsToFloat(floatBitsToInt(z) + 1)\n"
                               "                            : z + 1.5 / 16777215.0;\n}";
    const GLuint fixed = program(fixed_fs, one);
    const GLuint depth[2] = {program(depth_fs, one), program(depth_fs, four)};
    const GLuint off[2] = {program(off_fs, one), program(off_fs, four)};
    if (!fixed || !depth[0] || !depth[1] || !off[0] || !off[1])
        return printf("dbits: RESULT none, a program did not link\n"), 2;
    static GLfloat v[64 * 64 * 3][4];
    GLuint vao, vbo, q;
    glGenVertexArrays(1, &vao), glBindVertexArray(vao), glGenBuffers(1, &vbo), glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glGenQueries(1, &q);
    glEnableVertexAttribArray(0), glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, 0, nullptr);
    glEnable(GL_DEPTH_TEST), glDisable(GL_CULL_FACE), glViewport(0, 0, kN, kN);
    int cases = 0, differ = 0, broken = 0;
    for (const Format& f : kFmt)
        for (int ms = 0; ms < 2; ++ms) {
            GLuint fb, rb[2];
            glGenFramebuffers(1, &fb), glBindFramebuffer(GL_FRAMEBUFFER, fb), glGenRenderbuffers(2, rb);
            for (int i = 0; i < 2; ++i) {
                glBindRenderbuffer(GL_RENDERBUFFER, rb[i]);
                glRenderbufferStorageMultisample(GL_RENDERBUFFER, ms ? 4 : 0, i ? f.ifmt : GL_RGBA8, kN, kN);
                glFramebufferRenderbuffer(GL_FRAMEBUFFER, i ? f.att : GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, rb[i]);
            }
            GLint samples = 0, bits = 0;
            glGetIntegerv(GL_SAMPLES, &samples);
            glGetRenderbufferParameteriv(GL_RENDERBUFFER, GL_RENDERBUFFER_DEPTH_SIZE, &bits);
            if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE || samples != ms * 4 ||
                bits != static_cast<GLint>(f.bits)) {
                printf("dbits: %s with %d samples: no framebuffer\n", f.name, ms * 4), ++broken;
                continue;
            }
            uint64_t seen[4] = {}; // samples, those that the first control lets pass; for the second one the same
            for (uint32_t k = 0; k < 3 * kModes; ++k)
                for (const Size& s : kSize) {
                    const Shape& shape = kShape[k / kModes];
                    const uint32_t m = k % kModes;
                    g_prim = shape.prim;
                    const bool deep = m == kClamp || m == kClampOffset;
                    const bool offset = m == kOffset || m == kOffsetBack || m == kClampOffset;
                    (offset ? glEnable : glDisable)(GL_POLYGON_OFFSET_FILL), (deep ? glEnable : glDisable)(GL_DEPTH_CLAMP);
                    glPolygonOffset(m == kOffsetBack ? -1.0f : 1.5f, m == kOffsetBack ? -7.0f : 3.0f);
                    m == kRange ? glDepthRange(0.75, 0.25) : glDepthRange(0, 1);
                    uint64_t all = 0, equal = 0, less = 0, greater = 0, far = 0, texel = 0;
                    for (int r = 0; r < s.rounds; ++r) {
                        const int n = shapes(v, s, deep, shape.n);
                        glBufferData(GL_ARRAY_BUFFER, n * 16, v, GL_STREAM_DRAW);
                        clear();
                        const GLuint a = count(fixed, GL_ALWAYS, GL_TRUE, q, n), e = count(depth[ms], GL_EQUAL, GL_FALSE, q, n);
                        all += a, equal += e, seen[0] += a, seen[1] += count(fixed, GL_EQUAL, GL_FALSE, q, n);
                        glUseProgram(off[ms]);
                        glUniform1i(glGetUniformLocation(off[ms], "bits"), static_cast<GLint>(f.bits));
                        if (m == kPlain) seen[2] += a, seen[3] += count(off[ms], GL_EQUAL, GL_FALSE, q, n);
                        if (e == a) continue;
                        // how far apart
                        less += count(depth[ms], GL_LESS, GL_FALSE, q, n);
                        greater += count(depth[ms], GL_GREATER, GL_FALSE, q, n);
                        if (ms) continue;
                        uint32_t* const x = texels(f);
                        clear(), count(depth[ms], GL_ALWAYS, GL_TRUE, q, n);
                        uint32_t* const y = texels(f);
                        for (int i = 0; x && y && i < kN * kN; ++i) {
                            const uint32_t d = x[i] > y[i] ? x[i] - y[i] : y[i] - x[i];
                            texel += d != 0, far = d > far ? d : far;
                        }
                        free(x), free(y);
                    }
                    ++cases, differ += equal != all, broken += !all;
                    printf("%s %d sample%s, %s%s, %s: %llu of %llu equal", f.name, ms ? 4 : 1, ms ? "s" : "", shape.name, kMode[m],
                           s.name, ull(equal), ull(all));
                    if (equal != all) printf(", shader less %llu, greater %llu", ull(less), ull(greater));
                    if (equal != all && !ms) printf(", %llu texels up to %llu steps apart", ull(texel), ull(far));
                    printf("\n");
                }
            // Controls: the fixed function against itself passes everywhere, one step beside it nearly nowhere
            const bool good = seen[1] == seen[0] && seen[3] * 50 < seen[2];
            printf("%s %d sample%s, controls: fixed %llu of %llu, one step beside %llu of %llu: %s\n", f.name, ms ? 4 : 1,
                   ms ? "s" : "", ull(seen[1]), ull(seen[0]), ull(seen[3]), ull(seen[2]), good ? "good" : "BROKEN");
            broken += !good;
            glBindFramebuffer(GL_FRAMEBUFFER, 0), glDeleteFramebuffers(1, &fb), glDeleteRenderbuffers(2, rb);
        }
    glDisable(GL_POLYGON_OFFSET_FILL), glDisable(GL_DEPTH_CLAMP), glDepthRange(0, 1);
    const GLuint color = program("out float o; void main() { o = gl_FragCoord.z; }", one);
    broken += !color || !rounding(kFmt[0], color, q);
    if (const GLenum e = glGetError()) printf("dbits: OpenGL error %x\n", e), ++broken;
    if (broken) printf("dbits: RESULT none, %d broken\n", broken);
    else if (differ) printf("dbits: RESULT different in %d of %d cases\n", differ, cases);
    else printf("dbits: RESULT equal in all %d cases\n", cases);
    return broken ? 2 : differ != 0;
}

} // namespace

extern "C" int main() { return run(); }
