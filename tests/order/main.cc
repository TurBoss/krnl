// Depth and stencil tests of fragment shaders that store, against the same triangles without stores: order [check | cost]
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "GL/gl.h"
#include "libc/stdio.h"
#include "libc/stdlib.h"
#include "libc/string.h"
#include "libc/time.h"

namespace {

constexpr int kN = 256, kBig = 1024;

const char* const kVs = "#version 330\nlayout(location = 0) in vec4 p; flat out uint tri;\n"
                        "void main() { gl_Position = vec4(p.xyz, 1), tri = uint(p.w); }\n";
const char* const kFs = "#version 330\n#extension GL_ARB_shader_storage_buffer_object : enable\n#extension GL_ARB_shader_image_load_store : enable\n"
                        "#extension GL_ARB_shading_language_420pack : enable\n";
const char* const kMain = R"(
flat in uint tri;
out vec4 o;
#ifdef EARLY
layout(early_fragment_tests) in;
#endif
#ifdef STORE
layout(std430, binding = 0) buffer B { uint n[]; };
#endif
void main() {
    uvec2 c = uvec2(gl_FragCoord.xy);
#ifdef STORE
    n[c.y * 1024u + c.x] = tri;
#endif
#ifdef NEXT
    n[c.y * 1024u + c.x] += 1u;
#endif
#ifdef CUT
    if ((c.x * 3u + c.y * 5u + tri) % 7u < 2u) discard;
#endif
    o = vec4(uvec4(tri & 255u, tri >> 8u, 0u, 255u)) / 255.0;
})";

uint32_t g_seed = 1;
float rnd(float lo, float hi) {
    g_seed = g_seed * 1664525u + 1013904223u;
    return lo + (hi - lo) * static_cast<float>(g_seed >> 8) / 16777216.0f;
}

double ms_now() {
    timespec t{};
    clock_gettime(CLOCK_MONOTONIC, &t);
    return static_cast<double>(t.tv_sec) * 1e3 + static_cast<double>(t.tv_nsec) / 1e6;
}

GLuint program(const char* vs, const char* head, const char* defs, const char* fs) {
    const GLuint p = glCreateProgram();
    const char* text[2][3] = {{vs, "", ""}, {head, defs, fs}};
    char log[400] = "";
    GLint ok = 0;
    for (int i = 0; i < 2; ++i) {
        const GLuint s = glCreateShader(i ? GL_FRAGMENT_SHADER : GL_VERTEX_SHADER);
        glShaderSource(s, 3, text[i], nullptr), glCompileShader(s), glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
        if (!ok) glGetShaderInfoLog(s, sizeof log, nullptr, log), printf("order: compile: %s\n", log);
        glAttachShader(p, s), glDeleteShader(s);
    }
    glLinkProgram(p), glGetProgramiv(p, GL_LINK_STATUS, &ok);
    return ok ? p : 0;
}

struct Scene {
    const char* name;
    int n;
    float size, area; // pixels; size 0: slivers, -1: mixed
};

void triangles(GLfloat (*v)[4], const Scene& s, int view) {
    for (int i = 0; i < s.n; ++i) {
        const float size = s.size > 0 ? s.size : s.size < 0 ? (i % 9 ? rnd(2, 20) : 250.0f) : 100.0f;
        const float x = rnd(0, s.area), y = rnd(0, s.area), dx = rnd(-1, 1), dy = rnd(-1, 1);
        for (int k = 0; k < 3; ++k) {
            const float t = size * static_cast<float>(k) / 2;
            const float px = s.size == 0 ? x + dx * t + rnd(0, 2) : x + rnd(-size, size) / 2, py = s.size == 0 ? y + dy * t + rnd(0, 2) : y + rnd(-size, size) / 2;
            float* const p = v[i * 3 + k];
            p[0] = px * 2 / static_cast<float>(view) - 1, p[1] = py * 2 / static_cast<float>(view) - 1, p[2] = rnd(-0.99f, 0.99f), p[3] = static_cast<float>(i);
        }
    }
}

struct Target {
    GLuint fb = 0, tex[2] = {}; // colour, depth
    bool stencil;
    Target(GLenum zs, int size, int samples) : stencil(zs == GL_DEPTH24_STENCIL8 || zs == GL_DEPTH32F_STENCIL8) {
        const GLenum at = samples ? GL_TEXTURE_2D_MULTISAMPLE : GL_TEXTURE_2D;
        glGenFramebuffers(1, &fb), glBindFramebuffer(GL_FRAMEBUFFER, fb), glGenTextures(2, tex);
        for (int i = 0; i < 2; ++i) {
            glBindTexture(at, tex[i]);
            samples ? glTexStorage2DMultisample(at, samples, i ? zs : GL_RGBA8, size, size, GL_TRUE) : glTexStorage2D(at, 1, i ? zs : GL_RGBA8, size, size);
            if (!samples) glTexParameteri(at, GL_TEXTURE_MIN_FILTER, GL_NEAREST), glTexParameteri(at, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glFramebufferTexture2D(GL_FRAMEBUFFER, !i ? GL_COLOR_ATTACHMENT0 : stencil ? GL_DEPTH_STENCIL_ATTACHMENT : GL_DEPTH_ATTACHMENT, at, tex[i], 0);
        }
        glViewport(0, 0, size, size);
    }
    ~Target() { glDeleteFramebuffers(1, &fb), glDeleteTextures(2, tex); }
};

struct Format {
    const char* name;
    GLenum id;
};
constexpr Format kFormat[] = {{"16 bit", GL_DEPTH_COMPONENT16}, {"24 bit", GL_DEPTH_COMPONENT24}, {"24 bit, stencil", GL_DEPTH24_STENCIL8},
                              {"float", GL_DEPTH_COMPONENT32F}, {"float, stencil", GL_DEPTH32F_STENCIL8}};

// Colour, depth and stencil of every sample: 6 floats each
struct Reader {
    GLuint fb, rb, show[2][2]; // [samples][stencil]
    Reader() {
        glGenFramebuffers(1, &fb), glGenRenderbuffers(1, &rb), glBindRenderbuffer(GL_RENDERBUFFER, rb), glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA32F, kN, kN);
        glBindFramebuffer(GL_FRAMEBUFFER, fb), glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, rb);
        for (int ms = 0; ms < 2; ++ms)
            for (int st = 0; st < 2; ++st) {
                char fs[300];
                snprintf(fs, sizeof fs, "uniform %ssampler2D%s t; uniform int s; out vec4 o; void main() { o = vec4(texelFetch(t, ivec2(gl_FragCoord.xy), s)); }", st ? "u" : "", ms ? "MS" : "");
                show[ms][st] = program("#version 330\nvoid main() { gl_Position = vec4(gl_VertexID == 1 ? 3 : -1, gl_VertexID == 2 ? 3 : -1, 0, 1); }", "#version 330\n", "", fs);
            }
    }
    void read(const Target& t, int samples, float* out) {
        const GLenum at = samples ? GL_TEXTURE_2D_MULTISAMPLE : GL_TEXTURE_2D;
        GLuint vao, old;
        glGetIntegerv(GL_VERTEX_ARRAY_BINDING, reinterpret_cast<GLint*>(&old)), glGenVertexArrays(1, &vao), glBindVertexArray(vao);
        glDisable(GL_DEPTH_TEST), glDisable(GL_STENCIL_TEST), glBindFramebuffer(GL_FRAMEBUFFER, fb);
        for (int s = 0; s < (samples ? samples : 1); ++s)
            for (int k = 0; k < 3; ++k, out += kN * kN * 4) {
                const GLuint p = show[samples != 0][k == 2];
                if (k == 2 && !t.stencil) { memset(out, 0, kN * kN * 16); continue; }
                glBindTexture(at, t.tex[k != 0]);
                if (k && t.stencil) glTexParameteri(at, GL_DEPTH_STENCIL_TEXTURE_MODE, k == 2 ? GL_STENCIL_INDEX : GL_DEPTH_COMPONENT);
                glUseProgram(p), glUniform1i(glGetUniformLocation(p, "s"), samples ? s : 0), glDrawArrays(GL_TRIANGLES, 0, 3);
                glReadPixels(0, 0, kN, kN, GL_RGBA, GL_FLOAT, out);
            }
        glBindVertexArray(old), glDeleteVertexArrays(1, &vao);
    }
};

void state(bool stencil) {
    glEnable(GL_DEPTH_TEST), glDepthFunc(GL_LESS);
    stencil ? glEnable(GL_STENCIL_TEST) : glDisable(GL_STENCIL_TEST);
    glStencilFuncSeparate(GL_FRONT, GL_NOTEQUAL, 3, 7), glStencilOpSeparate(GL_FRONT, GL_INVERT, GL_INCR_WRAP, GL_DECR_WRAP);
    glStencilFuncSeparate(GL_BACK, GL_GEQUAL, 0x55, 0x7f), glStencilOpSeparate(GL_BACK, GL_DECR, GL_REPLACE, GL_INCR);
}

struct Kind {
    const char* name;
    const char *defs, *plain; // plain: the program that the hardware tests
    bool stencil, colour;     // colour: both have the same
};
constexpr Kind kKind[] = {
    {"late", "#define STORE\n", "", true, true},
    {"late, discard", "#define STORE\n#define CUT\n", "#define CUT\n", true, true},
    {"early", "#define STORE\n#define EARLY\n", "", true, true},
    {"early, discard", "#define STORE\n#define EARLY\n#define CUT\n", "", true, false},
    {"early, discard, no stores", "#define EARLY\n#define CUT\n", "", true, false},
    {"early, discard, no stencil", "#define STORE\n#define EARLY\n#define CUT\n", "", false, false},
};

GLuint g_vbo, g_buf;

void clear() {
    glClearColor(0, 0, 0, 0), glClearDepth(1), glClearStencil(5);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
}

int check() {
    constexpr Scene scenes[] = {{"tiny", 400, 3, 24}, {"small", 400, 12, 90}, {"slivers", 300, 0, 120}, {"large", 60, 300, 256}, {"mixed", 400, -1, 200}};
    constexpr size_t kFloats = kN * kN * 4 * 3;
    auto* v = static_cast<GLfloat(*)[4]>(malloc(400 * 48));
    float* got[2] = {static_cast<float*>(malloc(kFloats * 4 * 4)), static_cast<float*>(malloc(kFloats * 4 * 4))};
    if (!v || !got[0] || !got[1]) return printf("order: out of memory\n"), 1;
    int bad = 0, runs = 0, blind = 0;
    GLuint q;
    glGenQueries(1, &q);
    Reader reader;
    for (const Kind& k : kKind) {
        const GLuint p[2] = {program(kVs, kFs, k.plain, kMain), program(kVs, kFs, k.defs, kMain)};
        if (!p[0] || !p[1]) return ++bad;
        for (const Format& f : kFormat)
            for (int samples = 0; samples <= 4; samples += 4) {
                Target t(f.id, kN, samples);
                if (k.stencil && !t.stencil) continue;
                if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) { printf("order: no target, %s\n", f.name), ++bad; continue; }
                const size_t floats = kFloats * (samples ? 4 : 1);
                uint64_t differ[3] = {}, seen = 0;
                int counts = 0;
                for (const Scene& s : scenes)
                    for (int how = 0; how < 3; ++how) {
                        const int split = how ? how == 1 ? 7 : 1 : s.n; // triangles of a draw
                        triangles(v, s, kN), glBindBuffer(GL_ARRAY_BUFFER, g_vbo), glBufferData(GL_ARRAY_BUFFER, s.n * 48, v, GL_STREAM_DRAW);
                        GLuint passed[2] = {};
                        for (int i = 0; i < 2; ++i) {
                            glBindFramebuffer(GL_FRAMEBUFFER, t.fb), clear(), state(k.stencil && t.stencil), glUseProgram(p[i]);
                            glBeginQuery(GL_SAMPLES_PASSED, q);
                            for (int a = 0; a < s.n; a += split) glDrawArrays(GL_TRIANGLES, a * 3, (s.n - a < split ? s.n - a : split) * 3);
                            glEndQuery(GL_SAMPLES_PASSED), glGetQueryObjectuiv(q, GL_QUERY_RESULT, &passed[i]), reader.read(t, samples, got[i]);
                        }
                        ++runs, counts += passed[0] != passed[1], seen += passed[0];
                        for (size_t i = 0; i < floats; ++i) differ[i / (kN * kN * 4) % 3] += got[0][i] != got[1][i];
                    }
                const bool ok = !counts && !(k.colour && differ[0]) && !differ[1] && !differ[2];
                bad += !ok, blind += !seen;
                printf("%s, %s, %d samples: %s", k.name, f.name, samples, ok ? "equal\n" : "");
                if (!ok) printf("colour %d depth %d stencil %d values, %d counts differ <--\n", k.colour ? int(differ[0]) : 0, int(differ[1]), int(differ[2]), counts);
            }
        glDeleteProgram(p[0]), glDeleteProgram(p[1]);
    }
    printf("order: RESULT %d draws compared, %d cases wrong, %d saw nothing\n", runs, bad, blind);
    glDeleteQueries(1, &q), free(v), free(got[0]), free(got[1]);
    return bad + blind;
}

// Each draw adds to what the one before has written, with a barrier between them
int chain() {
    constexpr int kDraws = 64;
    constexpr GLfloat v[3][4] = {{-1, -1, 0, 0}, {3, -1, 0, 0}, {-1, 3, 0, 0}};
    const GLuint p = program(kVs, kFs, "layout(std430, binding = 0) coherent buffer B { uint n[]; };\n#define NEXT\n", kMain);
    auto* n = static_cast<uint32_t*>(malloc(kBig * kN * 4));
    if (!p || !n) return 1;
    Target t(GL_DEPTH24_STENCIL8, kN, 0);
    glDisable(GL_DEPTH_TEST), glDisable(GL_STENCIL_TEST), glUseProgram(p), memset(n, 0, kBig * kN * 4);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, g_buf), glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, kBig * kN * 4, n);
    glBindBuffer(GL_ARRAY_BUFFER, g_vbo), glBufferData(GL_ARRAY_BUFFER, sizeof v, v, GL_STREAM_DRAW);
    for (int i = 0; i < kDraws; ++i) glDrawArrays(GL_TRIANGLES, 0, 3), glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
    glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT), glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, kBig * kN * 4, n);
    int wrong = 0;
    for (int y = 0; y < kN; ++y)
        for (int x = 0; x < kN; ++x) wrong += n[y * kBig + x] != kDraws;
    printf("order: BARRIER %d of %d pixels lack a draw\n", wrong, kN * kN);
    glDeleteProgram(p), free(n);
    return wrong != 0;
}

int cost() {
    constexpr struct {
        const char *name, *defs;
        GLenum zs;
        bool stencil;
    } kinds[] = {{"hardware, stencil", "", GL_DEPTH24_STENCIL8, true},
                 {"hardware, store, no stencil", "#define STORE\n", GL_DEPTH24_STENCIL8, false},
                 {"shader, store, stencil", "#define STORE\n", GL_DEPTH24_STENCIL8, true},
                 {"hardware, early, store", "#define STORE\n#define EARLY\n", GL_DEPTH_COMPONENT24, false},
                 {"shader, early, store, discard", "#define STORE\n#define EARLY\n#define CUT\n", GL_DEPTH_COMPONENT24, false},
                 {"the same with stencil in the format", "#define STORE\n#define EARLY\n#define CUT\n", GL_DEPTH24_STENCIL8, false}};
    constexpr Scene scenes[] = {{"full screen x 40", 40, 0, 0}, {"20000 of 8 px", 20000, 12, kBig}, {"20000 of 8 px in 128 x 128", 20000, 12, 128},
                                {"2000 of 80 px", 2000, 120, kBig}, {"200 draws of 80 px", 200, 120, kBig}};
    auto* v = static_cast<GLfloat(*)[4]>(malloc(20000 * 48));
    if (!v) return 1;
    for (const Scene& s : scenes) {
        triangles(v, s, kBig);
        const int split = s.n == 200 ? 1 : s.n;
        for (int i = 0; !s.size && i < s.n; ++i)
            for (int k = 0; k < 3; ++k) v[i * 3 + k][0] = k == 1 ? 3 : -1, v[i * 3 + k][1] = k == 2 ? 3 : -1;
        glBindBuffer(GL_ARRAY_BUFFER, g_vbo), glBufferData(GL_ARRAY_BUFFER, s.n * 48, v, GL_STATIC_DRAW);
        for (const auto& k : kinds) {
            const GLuint p = program(kVs, kFs, k.defs, kMain);
            if (!p) return 1;
            Target t(k.zs, kBig, 0);
            double best = 1e9, all = 0;
            for (int r = 0; r < 8; ++r) {
                clear(), state(k.stencil), glUseProgram(p), glFinish();
                const double at = ms_now();
                for (int a = 0; a < s.n; a += split) glDrawArrays(GL_TRIANGLES, a * 3, split * 3);
                glFinish();
                const double ms = ms_now() - at;
                best = ms < best ? ms : best, all += ms;
            }
            printf("cost, %s, %s: best %.3f ms, mean %.3f ms\n", s.name, k.name, best, all / 8), glDeleteProgram(p);
        }
    }
    free(v);
    return 0;
}

} // namespace

extern "C" int main(int argc, char** argv) {
    if (!glCreateContext()) return printf("order: no context\n"), 2;
    while (glGetError()) {}
    printf("order: %s\n", reinterpret_cast<const char*>(glGetString(GL_RENDERER)));
    GLuint vao;
    glGenVertexArrays(1, &vao), glBindVertexArray(vao), glGenBuffers(1, &g_vbo), glGenBuffers(1, &g_buf);
    glBindBuffer(GL_ARRAY_BUFFER, g_vbo), glEnableVertexAttribArray(0), glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, 0, nullptr);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, g_buf), glBufferData(GL_SHADER_STORAGE_BUFFER, kBig * kBig * 4, nullptr, GL_DYNAMIC_COPY);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, g_buf);
    const bool all = argc < 2;
    int bad = 0;
    if (all || !strcmp(argv[1], "check")) bad += check() + chain();
    if (all || !strcmp(argv[1], "cost")) bad += cost();
    if (const GLenum e = glGetError()) printf("order: OpenGL error %x\n", e), ++bad;
    return bad != 0;
}
