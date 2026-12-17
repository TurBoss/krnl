// Whether gl_FragCoord.z is the depth of the fixed function to the last bit, also with polygon offset and depth clamping: dbits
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
const Format kFmt[] = {
    {"depth16", GL_DEPTH_COMPONENT16, GL_DEPTH_COMPONENT, GL_UNSIGNED_SHORT, GL_DEPTH_ATTACHMENT, 16},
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

// Triangles that do not overlap, each in a cell of its own; without a size one that reaches far out of the view
int triangles(GLfloat (*v)[4], const Size& s, bool deep) {
    const int side = s.px ? kN / s.px : 1;
    const float cell = 2.0f * static_cast<float>(s.px) / kN;
    for (int i = 0; i < side * side * 3; ++i) {
        const float x = static_cast<float>(i / 3 % side) * cell - 1, y = static_cast<float>(i / 3 / side) * cell - 1;
        const float w = rnd(0.5f, 4.0f);
        const float z = deep ? rnd(-2.0f, 2.0f) : s.px ? rnd(-1.0f, 1.0f) : rnd(-1.5f, 1.5f);
        v[i][0] = (s.px ? x + rnd(0, cell) : rnd(-4.0f, 4.0f)) * w;
        v[i][1] = (s.px ? y + rnd(0, cell) : rnd(-4.0f, 4.0f)) * w;
        v[i][2] = z * w, v[i][3] = w;
    }
    return side * side * 3;
}

GLuint count(GLuint p, GLenum func, GLboolean write, GLuint q, int n) {
    GLuint got = 0;
    glUseProgram(p), glDepthFunc(func), glDepthMask(write);
    glBeginQuery(GL_SAMPLES_PASSED, q), glDrawArrays(GL_TRIANGLES, 0, n), glEndQuery(GL_SAMPLES_PASSED);
    glGetQueryObjectuiv(q, GL_QUERY_RESULT, &got);
    return got;
}

void clear() { glDepthMask(GL_TRUE), glClearDepth(0.5), glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT); }

uint32_t* texels(const Format& f) {
    auto* d = static_cast<uint32_t*>(calloc(kN * kN, 4));
    if (!d) return nullptr;
    glReadPixels(0, 0, kN, kN, f.fmt, f.type, d);
    if (f.bits == 16)
        for (int i = kN * kN; i-- > 0;) d[i] = reinterpret_cast<const uint16_t*>(d)[i];
    for (int i = 0; f.bits == 24 && i < kN * kN; ++i) d[i] >>= 8;
    return d;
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
                               "                            : z + 1.5 / (bits == 16 ? 65535.0 : 16777215.0);\n}";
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
            GLint samples = 0;
            glGetIntegerv(GL_SAMPLES, &samples);
            if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE || samples != ms * 4) {
                printf("dbits: %s with %d samples: no framebuffer\n", f.name, ms * 4), ++broken;
                continue;
            }
            uint64_t seen[4] = {}; // samples, those that the first control lets pass; for the second one the same
            for (uint32_t m = 0; m < kModes; ++m)
                for (const Size& s : kSize) {
                    const bool deep = m == kClamp || m == kClampOffset;
                    const bool offset = m == kOffset || m == kOffsetBack || m == kClampOffset;
                    (offset ? glEnable : glDisable)(GL_POLYGON_OFFSET_FILL), (deep ? glEnable : glDisable)(GL_DEPTH_CLAMP);
                    glPolygonOffset(m == kOffsetBack ? -1.0f : 1.5f, m == kOffsetBack ? -7.0f : 3.0f);
                    m == kRange ? glDepthRange(0.75, 0.25) : glDepthRange(0, 1);
                    uint64_t all = 0, equal = 0, less = 0, greater = 0, far = 0, texel = 0;
                    for (int r = 0; r < s.rounds; ++r) {
                        const int n = triangles(v, s, deep);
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
                    printf("%s %d sample%s, %s, %s: %llu of %llu equal", f.name, ms ? 4 : 1, ms ? "s" : "", kMode[m], s.name,
                           ull(equal), ull(all));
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
    if (const GLenum e = glGetError()) printf("dbits: OpenGL error %x\n", e), ++broken;
    if (broken) printf("dbits: RESULT none, %d broken\n", broken);
    else if (differ) printf("dbits: RESULT different in %d of %d cases\n", differ, cases);
    else printf("dbits: RESULT equal in all %d cases\n", cases);
    return broken ? 2 : differ != 0;
}

} // namespace

extern "C" int main() { return run(); }
