// Render targets that need more memory than video memory has, each texel checked: bigbuf [MiB [MiB held by the program [kind [seconds they stay]]]]
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "GL/gl.h"
#include <stdint.h>
#include "libc/stdio.h"
#include "libc/stdlib.h"
#include "libc/string.h"
#include "libc/unistd.h"

namespace {

struct Format { const char* name; GLenum internal, type; uint32_t bytes; bool texture; };
constexpr Format kFormats[] = {
    {"RGBA8 textures", GL_RGBA8, GL_UNSIGNED_BYTE, 4, true}, {"RGBA32F textures", GL_RGBA32F, GL_FLOAT, 16, true}, {"RGBA8 renderbuffers", GL_RGBA8, GL_UNSIGNED_BYTE, 4, false}};
constexpr int kPatch = 300;

// What target i shows at (x, y): its own colour left, that of its neighbour right, a patch from the CPU
uint32_t red(int i) { return static_cast<uint32_t>(i * 37 + 11) % 256u; }

void target(GLuint fbo, int dim) { glBindFramebuffer(GL_FRAMEBUFFER, fbo), glViewport(0, 0, dim, dim); }

void texture(GLuint tex, const Format& f, int dim) {
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST), glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, static_cast<GLint>(f.internal), dim, dim, 0, GL_RGBA, f.type, nullptr);
}

uint64_t wrong(const Format& f, const void* px, int dim, int i, int n, int* first) {
    uint64_t bad = 0;
    for (int y = 0; y < dim; ++y)
        for (int x = 0; x < dim; ++x) {
            uint32_t want[4] = {red(x < dim / 2 ? i : (i + 1) % n), x < dim / 2 && y >= dim / 2 ? 255u : 0u, 51, 255};
            if (x >= 100 && x < 100 + kPatch && y >= 40 && y < 40 + kPatch)
                want[0] = static_cast<uint32_t>(x - 100) & 255u, want[1] = static_cast<uint32_t>(y - 40) & 255u, want[2] = red(i);
            const size_t at = (static_cast<size_t>(y) * static_cast<size_t>(dim) + static_cast<size_t>(x)) * 4u;
            bool ok = true;
            for (uint32_t c = 0; c < 4; ++c) {
                const float v = f.bytes == 4 ? static_cast<float>(static_cast<const uint8_t*>(px)[at + c]) : static_cast<const float*>(px)[at + c] * 255.0f;
                const float d = v - static_cast<float>(want[c]);
                ok &= d < 0.6f && d > -0.6f;
            }
            if (!ok && !bad++) first[0] = x, first[1] = y;
        }
    return bad;
}

int run(const Format& f, int dim, int mib, int stay) {
    const size_t bytes = static_cast<size_t>(dim) * static_cast<size_t>(dim) * f.bytes;
    const int n = static_cast<int>((static_cast<uint64_t>(mib) << 20) / bytes);
    auto* tex = static_cast<GLuint*>(malloc(sizeof(GLuint) * static_cast<size_t>(n)));
    auto* fbo = static_cast<GLuint*>(malloc(sizeof(GLuint) * static_cast<size_t>(n)));
    auto* rb = static_cast<GLuint*>(malloc(sizeof(GLuint) * static_cast<size_t>(n)));
    GLuint depth = 0, small = 0, small_fbo = 0; // the patch for renderbuffers, which take no uploads
    void* px = malloc(bytes);
    auto* patch = static_cast<uint8_t*>(malloc(kPatch * kPatch * 4));
    if (n < 2 || !tex || !fbo || !rb || !px || !patch) return printf("bigbuf: no memory\n"), 1;
    glGenTextures(n, tex), glGenRenderbuffers(n, rb), glGenFramebuffers(n, fbo);
    if (!f.texture) {
        glGenTextures(1, &small), glGenFramebuffers(1, &small_fbo);
        texture(small, f, kPatch), target(small_fbo, kPatch);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, small, 0);
    }
    for (int i = 0; i < n; ++i) {
        target(fbo[i], dim);
        if (f.texture) {
            texture(tex[i], f, dim);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex[i], 0);
        } else {
            glBindRenderbuffer(GL_RENDERBUFFER, rb[i]), glRenderbufferStorage(GL_RENDERBUFFER, f.internal, dim, dim);
            glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, rb[i]);
        }
        if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE || glGetError()) return printf("bigbuf: %s target %d of %d refused\n", f.name, i, n), 1;
        glClearColor(static_cast<float>(red(i)) / 255.0f, 0, 0.2f, 1), glClear(GL_COLOR_BUFFER_BIT);
    }
    if (!f.texture) glGenRenderbuffers(1, &depth), glBindRenderbuffer(GL_RENDERBUFFER, depth), glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, dim, dim);
    glMatrixMode(GL_PROJECTION), glLoadIdentity(), glMatrixMode(GL_MODELVIEW), glLoadIdentity();
    for (int i = 0; i < n; ++i) { // the upper left quarter drawn
        target(fbo[i], dim);
        glColor4f(static_cast<float>(red(i)) / 255.0f, 1, 0.2f, 1);
        if (depth) glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, depth), glEnable(GL_DEPTH_TEST), glClear(GL_DEPTH_BUFFER_BIT);
        glRectf(-1, 0, 0, 1);
        if (!depth) continue;
        glColor4f(1, 0, 1, 1), glTranslatef(0, 0, 0.5f), glRectf(-1, 0, 0, 1), glLoadIdentity(); // hidden behind the first
        glDisable(GL_DEPTH_TEST), glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, 0);
    }
    glColor4f(1, 1, 1, 1), glEnable(GL_TEXTURE_2D), glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
    for (int i = 0; i < n; ++i) { // the right half sampled or copied from the lower left quarter of the neighbour
        target(fbo[i], dim);
        if (i & 1 || !f.texture) {
            glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo[(i + 1) % n]), glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fbo[i]);
            for (int half = 0; half < 2; ++half)
                glBlitFramebuffer(0, 0, dim / 2, dim / 2, dim / 2, half * dim / 2, dim, (half + 1) * dim / 2, GL_COLOR_BUFFER_BIT, GL_NEAREST);
        } else {
            glBindTexture(GL_TEXTURE_2D, tex[(i + 1) % n]);
            glBegin(GL_QUADS);
            glTexCoord2f(0, 0), glVertex2f(0, -1), glTexCoord2f(0.5f, 0), glVertex2f(1, -1);
            glTexCoord2f(0.5f, 0.5f), glVertex2f(1, 1), glTexCoord2f(0, 0.5f), glVertex2f(0, 1);
            glEnd();
        }
    }
    glDisable(GL_TEXTURE_2D);
    for (int i = 0; i < n; ++i) {
        for (int y = 0; y < kPatch; ++y)
            for (int x = 0; x < kPatch; ++x) {
                uint8_t* p = patch + (y * kPatch + x) * 4;
                p[0] = static_cast<uint8_t>(x), p[1] = static_cast<uint8_t>(y), p[2] = static_cast<uint8_t>(red(i)), p[3] = 255;
            }
        glBindTexture(GL_TEXTURE_2D, f.texture ? tex[i] : small);
        glTexSubImage2D(GL_TEXTURE_2D, 0, f.texture ? 100 : 0, f.texture ? 40 : 0, kPatch, kPatch, GL_RGBA, GL_UNSIGNED_BYTE, patch);
        if (f.texture) continue;
        glBindFramebuffer(GL_READ_FRAMEBUFFER, small_fbo), glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fbo[i]);
        glBlitFramebuffer(0, 0, kPatch, kPatch, 100, 40, 100 + kPatch, 40 + kPatch, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    }
    int failed = 0;
    for (int i = 0; i < n; ++i) {
        int at[2] = {};
        target(fbo[i], dim);
        memset(px, 0x5a, bytes);
        glReadPixels(0, 0, dim, dim, GL_RGBA, f.type, px);
        if (const uint64_t bad = wrong(f, px, dim, i, n, at)) ++failed, printf("bigbuf: FAIL %s target %d: %u wrong texels, first %d,%d\n", f.name, i, static_cast<uint32_t>(bad), at[0], at[1]);
    }
    const GLenum err = glGetError();
    printf("bigbuf: %s, %d targets of %u MiB, %d wrong, error 0x%x\n", f.name, n, static_cast<uint32_t>(bytes >> 20), failed, err);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    if (stay) printf("bigbuf: %d s with full memory\n", stay), sleep(static_cast<unsigned>(stay));
    glDeleteFramebuffers(n, fbo), glDeleteTextures(n, tex), glDeleteRenderbuffers(n, rb);
    if (small) glDeleteFramebuffers(1, &small_fbo), glDeleteTextures(1, &small), glDeleteRenderbuffers(1, &depth);
    free(tex), free(rb), free(fbo), free(px), free(patch);
    return failed || err;
}

} // namespace

extern "C" int main(int argc, char** argv) {
    const int mib = argc > 1 ? atoi(argv[1]) : 640, hold = argc > 2 ? atoi(argv[2]) : 0;
    constexpr size_t kStep = 16u << 20; // memory held meanwhile, so that the buffers come from above 4 GiB
    for (int i = 0; i < hold / 16; ++i) {
        auto* p = static_cast<volatile uint8_t*>(malloc(kStep));
        if (!p) return printf("bigbuf: only %d MiB to hold\n", i * 16), 1;
        for (size_t k = 0; k < kStep; k += 4096) p[k] = 1;
    }
    if (!glCreateContext()) return printf("bigbuf: no context\n"), 1;
    int bad = 0;
    const int only = argc > 3 ? atoi(argv[3]) : -1, stay = argc > 4 ? atoi(argv[4]) : 0;
    for (const Format& f : kFormats)
        if (only < 0 || &f == &kFormats[only]) bad += run(f, f.bytes == 4 ? 2048 : 1024, mib, stay);
    printf("bigbuf: %s\n", bad ? "FAIL" : "all targets right");
    return bad;
}
