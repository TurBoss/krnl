// OpenGL micro benchmark: reading the window back, by rectangle, format and as a screenshot
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "bench.h"
#include "libc/fcntl.h"
#include "libc/stdlib.h"
#include "libc/string.h"
#include "libc/unistd.h"

namespace glbench {

namespace {

struct Rect {
    int x, y, w, h;
};
struct Format {
    const char* name;
    GLenum format, type;
    int bytes;
    int order[3];  // place of red, green and blue
    int slack;     // of a component in 1/255
};
constexpr Format kFormats[] = {
    {"RGBA bytes", GL_RGBA, GL_UNSIGNED_BYTE, 4, {0, 1, 2}, 0},
    {"BGRA bytes", GL_BGRA, GL_UNSIGNED_BYTE, 4, {2, 1, 0}, 0},
    {"RGB bytes", GL_RGB, GL_UNSIGNED_BYTE, 3, {0, 1, 2}, 0},
    {"RGB 5:6:5", GL_RGB, GL_UNSIGNED_SHORT_5_6_5, 2, {0, 1, 2}, 5},
    {"RGBA floats", GL_RGBA, GL_FLOAT, 16, {0, 1, 2}, 0},
};

int g_w = 0, g_h = 0;

// Different for every pixel of a window
int texel(int x, int y, int c) { return c == 0 ? x & 255 : c == 1 ? y & 255 : (x >> 8 & 15) << 4 | (y >> 8 & 15); }

int component(const Format& f, const uint8_t* p, int c) {
    if (f.type == GL_UNSIGNED_BYTE) return p[f.order[c]];
    if (f.type == GL_FLOAT) {
        float v;
        memcpy(&v, p + c * 4, 4);
        return static_cast<int>(v * 255.0f + 0.5f);
    }
    uint16_t v;
    memcpy(&v, p, 2);
    return c == 0 ? (v >> 11) * 255 / 31 : c == 1 ? (v >> 5 & 63) * 255 / 63 : (v & 31) * 255 / 31;
}

// Rows of `row` pixels, the rectangle two rows and one pixel into them; nothing else may change
bool right(const Format& f, const Rect& r, uint8_t* out) {
    const int row = r.w + 3, rows = r.h + 4;
    memset(out, 0x5a, static_cast<size_t>(row) * rows * f.bytes);
    glPixelStorei(GL_PACK_ALIGNMENT, 1), glPixelStorei(GL_PACK_ROW_LENGTH, row);
    glPixelStorei(GL_PACK_SKIP_ROWS, 2), glPixelStorei(GL_PACK_SKIP_PIXELS, 1);
    glReadPixels(r.x, r.y, r.w, r.h, f.format, f.type, out);
    glPixelStorei(GL_PACK_ROW_LENGTH, 0), glPixelStorei(GL_PACK_SKIP_ROWS, 0), glPixelStorei(GL_PACK_SKIP_PIXELS, 0);
    for (int y = 0; y < rows; ++y)
        for (int x = 0; x < row; ++x) {
            const uint8_t* p = out + (static_cast<size_t>(y) * row + x) * f.bytes;
            const int sx = x - 1, sy = y - 2;
            bool ok = true;
            if (sx < 0 || sy < 0 || sx >= r.w || sy >= r.h) {
                for (int i = 0; i < f.bytes; ++i) ok = ok && p[i] == 0x5a;
            } else {
                for (int c = 0; c < 3; ++c) {
                    const int d = component(f, p, c) - texel(r.x + sx, r.y + sy, c);
                    ok = ok && d <= f.slack && -d <= f.slack;
                }
            }
            if (ok) continue;
            printf("WRONG %s %d,%d %dx%d: pixel %d,%d\n", f.name, r.x, r.y, r.w, r.h, sx, sy);
            return false;
        }
    return true;
}

uint32_t pictures(uint8_t* out) {
    uint32_t wrong = 0;
    const Rect rects[] = {{0, 0, 1, 1}, {g_w - 1, g_h - 1, 1, 1}, {127, 7, 2, 2}, {125, 5, 7, 5}, {3, 1, 9, 7}, {121, 13, 16, 4}, {255, 3, 17, 33},
                          {1, g_h - 35, 129, 33}, {g_w - 131, 9, 131, 21}, {5, 3, g_w - 9, 11}, {7, 5, 3, g_h - 9}, {0, 0, g_w, g_h}, {1, 1, g_w - 2, g_h - 2}};
    for (const Format& f : kFormats)
        for (const Rect& r : rects) wrong += !right(f, r, out);
    // What was drawn just before has to be there
    glEnable(GL_SCISSOR_TEST);
    for (int i = 0; i < 64; ++i) {
        const int at = i * 11 % (g_h - 24), side = i & 1 ? 20 : 2;
        uint8_t* last = out + (static_cast<size_t>(side) * side - 1) * 4;
        glScissor(at, at, side, side), glClearColor(static_cast<float>(i) / 255.0f, 1, 0, 1), glClear(GL_COLOR_BUFFER_BIT);
        glReadPixels(at, at, side, side, GL_RGBA, GL_UNSIGNED_BYTE, out);
        if (out[0] == i && last[0] == i && last[1] == 255) continue;
        printf("WRONG after a clear: %d instead of %d\n", last[0], i), ++wrong;
    }
    glDisable(GL_SCISSOR_TEST);
    return wrong;
}

void screenshot(uint8_t* out, size_t bytes) {
    const int fd = open(fb_node("data"), O_RDONLY);
    if (fd < 0) return;
    bench("screen, all of the framebuffer data", 1, [&] {
        for (size_t at = 0; at < bytes;) {
            const auto n = pread(fd, out + at, bytes - at < 65536u ? bytes - at : 65536u, static_cast<off_t>(at));
            if (n <= 0) break;
            at += static_cast<size_t>(n);
        }
    });
    close(fd);
}

} // namespace

uint32_t read_tests() {
    g_w = static_cast<int>(glGetWidth()), g_h = static_cast<int>(glGetHeight());
    printf("[glbench] window %dx%d\n", g_w, g_h);
    const size_t texels = static_cast<size_t>(g_w + 3) * (g_h + 4);
    auto* out = static_cast<uint8_t*>(malloc(texels * 16));
    if (!out) return 1;
    for (int y = 0; y < g_h; ++y)
        for (int x = 0; x < g_w; ++x) {
            uint8_t* p = out + (static_cast<size_t>(y) * g_w + x) * 4;
            for (int c = 0; c < 3; ++c) p[c] = static_cast<uint8_t>(texel(x, y, c));
            p[3] = 255;
        }
    glViewport(0, 0, g_w, g_h);
    glMatrixMode(GL_PROJECTION), glLoadIdentity(), glOrtho(0, g_w, 0, g_h, -1, 1);
    glMatrixMode(GL_MODELVIEW), glLoadIdentity();
    glDisable(GL_DEPTH_TEST), glDisable(GL_BLEND), glDisable(GL_TEXTURE_2D);
    glRasterPos2i(0, 0), glDrawPixels(g_w, g_h, GL_RGBA, GL_UNSIGNED_BYTE, out);
    const uint32_t wrong = pictures(out);
    const Rect sizes[] = {{3, 3, 1, 1}, {3, 3, 4, 1}, {3, 3, 8, 1}, {3, 3, 16, 1}, {3, 3, 4, 8}, {3, 3, 8, 8}, {3, 3, 64, 1}, {3, 3, 1, 64},
                          {3, 3, 16, 8}, {3, 3, 16, 16}, {3, 3, 32, 32}, {3, 3, 64, 64}, {0, 0, 256, 256}, {0, 0, g_w, g_h}};
    for (const Rect& r : sizes) {
        char name[40];
        snprintf(name, sizeof(name), "read %dx%d", r.w, r.h);
        bench(name, 1, [&] { glReadPixels(r.x, r.y, r.w, r.h, GL_BGRA, GL_UNSIGNED_BYTE, out); });
    }
    for (const Format& f : kFormats) {
        char name[40];
        snprintf(name, sizeof(name), "window as %s", f.name);
        bench(name, 1, [&] { glReadPixels(0, 0, g_w, g_h, f.format, f.type, out); });
    }
    glSwapBuffers();
    screenshot(out, static_cast<size_t>(g_w) * g_h * 4);
    free(out);
    return wrong;
}

} // namespace glbench
