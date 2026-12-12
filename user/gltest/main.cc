// Piglit-style automated OpenGL 1.x hardware conformance test suite
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "GL/gl.h"
#include "libc/fcntl.h"
#include "libc/stdio.h"
#include "libc/stdlib.h"
#include "libc/string.h"
#include "libc/unistd.h"

namespace {

int g_pass = 0;
int g_fail = 0;

bool near_u8(uint8_t a, uint8_t b, int tol) {
    int d = static_cast<int>(a) - static_cast<int>(b);
    if (d < 0) d = -d;
    return d <= tol;
}

void probe_pixel(const char* name, int x, int y, uint8_t er, uint8_t eg, uint8_t eb, int tol = 18) {
    uint8_t px[4]{};
    glReadPixels(x, y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
    const bool ok = near_u8(px[0], er, tol) && near_u8(px[1], eg, tol) && near_u8(px[2], eb, tol);
    if (ok) {
        ++g_pass;
        printf("[PASS] %-20s @(%d,%d) got=(%u,%u,%u) exp=(%u,%u,%u)\n",
               name, x, y, px[0], px[1], px[2], er, eg, eb);
    }
    if (!ok) {
        uint8_t px2[4]{};
        glReadPixels(x, y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px2);
        ++g_fail;
        printf("[FAIL] %-20s @(%d,%d) got=(%u,%u,%u) retry=(%u,%u,%u) exp=(%u,%u,%u)\n",
               name, x, y, px[0], px[1], px[2], px2[0], px2[1], px2[2], er, eg, eb);
    }
}

void set_ortho(int w, int h) {
    glViewport(0, 0, w, h);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(0.0, static_cast<double>(w), 0.0, static_cast<double>(h), -1.0, 1.0);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
}

void draw_quad(float x0, float y0, float x1, float y1, float z = 0.0f,
               float u0 = 0.0f, float v0 = 0.0f, float u1 = 1.0f, float v1 = 1.0f) {
    glBegin(GL_QUADS);
    glTexCoord2f(u0, v0); glVertex3f(x0, y0, z);
    glTexCoord2f(u1, v0); glVertex3f(x1, y0, z);
    glTexCoord2f(u1, v1); glVertex3f(x1, y1, z);
    glTexCoord2f(u0, v1); glVertex3f(x0, y1, z);
    glEnd();
}

void dump_ppm(const char* path, int w, int h) {
    auto* rgb = static_cast<uint8_t*>(malloc(static_cast<size_t>(w) * static_cast<size_t>(h) * 3u));
    if (!rgb) return;
    glReadPixels(0, 0, w, h, GL_RGB, GL_UNSIGNED_BYTE, rgb);
    const int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC);
    if (fd >= 0) {
        char hdr[64]{};
        const int hl = snprintf(hdr, sizeof(hdr), "P6\n%d %d\n255\n", w, h);
        (void)write(fd, hdr, static_cast<size_t>(hl));
        const size_t rb = static_cast<size_t>(w) * 3u;
        for (int y = h - 1; y >= 0; --y) {
            const uint8_t* row = rgb + static_cast<size_t>(y) * rb;
            size_t off = 0;
            while (off < rb) {
                const size_t ch = (rb - off > 1024u) ? 1024u : (rb - off);
                const ssize_t wr = write(fd, row + off, ch);
                if (wr <= 0) break;
                off += static_cast<size_t>(wr);
            }
        }
        close(fd);
        printf("[gltest] dumped %dx%d -> %s\n", w, h, path);
    }
    free(rgb);
}

} // namespace

extern "C" int main(int argc, char** argv) {
    const char* dump_path = (argc > 1 && argv[1][0]) ? argv[1] : nullptr;
    if (!glCreateContext()) {
        printf("[gltest] glCreateContext failed\n");
        return 1;
    }
    const int W = static_cast<int>(glGetWidth());
    const int H = static_cast<int>(glGetHeight());
    printf("[gltest] renderer=%s %dx%d\n",
           reinterpret_cast<const char*>(glGetString(GL_RENDERER)), W, H);

    // Clear whole screen to dark slate
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_TEXTURE_2D);
    glDisable(GL_BLEND);
    glDisable(GL_ALPHA_TEST);
    glDisable(GL_CULL_FACE);
    glClearColor(0.2f, 0.4f, 0.6f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    set_ortho(W, H);

    // 1. Clear color
    probe_pixel("clear_color", 10, 10, 51, 102, 153);

    // 2. Gouraud solid quad & triangle (tile 0: x=0..160, y=H-160..H)
    glBegin(GL_TRIANGLES);
    glColor3f(1.0f, 0.0f, 0.0f); glVertex2f(20.0f, 40.0f);
    glColor3f(0.0f, 1.0f, 0.0f); glVertex2f(140.0f, 40.0f);
    glColor3f(0.0f, 0.0f, 1.0f); glVertex2f(80.0f, 160.0f);
    glEnd();
    probe_pixel("gouraud_center", 80, 80, 85, 85, 85, 25);

    // 3. Depth test GL_LESS + GL_LEQUAL (x=180..300, y=40..160)
    glEnable(GL_DEPTH_TEST);
    glDepthMask(GL_TRUE);
    glDepthFunc(GL_LESS);
    glColor3f(1.0f, 0.0f, 0.0f); draw_quad(180, 40, 300, 160, -0.5f); // far (NDC z=+0.5)
    glColor3f(0.0f, 1.0f, 0.0f); draw_quad(180, 40, 300, 160,  0.5f); // near (NDC z=-0.5)
    glColor3f(0.0f, 0.0f, 1.0f); draw_quad(180, 40, 300, 160, -0.8f); // farther -> rejected
    probe_pixel("depth_less", 240, 100, 0, 255, 0);

    glDepthFunc(GL_LEQUAL);
    glColor3f(1.0f, 1.0f, 0.0f); draw_quad(180, 40, 300, 160, 0.5f); // same z -> passes LEQUAL
    probe_pixel("depth_lequal", 240, 100, 255, 255, 0);

    // 3b. Far depth (>32768) GL_LEQUAL test (verifies unsigned 16.16 Z range)
    glDepthFunc(GL_LESS);
    glColor3f(0.0f, 0.0f, 1.0f); draw_quad(180, 40, 230, 90, -0.6f); // rejected against 0.5f
    probe_pixel("depth_far_rej", 205, 65, 255, 255, 0);
    glClear(GL_DEPTH_BUFFER_BIT);
    glColor3f(0.5f, 0.0f, 0.5f); draw_quad(180, 40, 230, 90, -0.6f); // NDC z=+0.6 -> z16=52428
    glDepthFunc(GL_LEQUAL);
    glColor3f(0.0f, 1.0f, 1.0f); draw_quad(180, 40, 230, 90, -0.6f); // same far z -> passes LEQUAL
    probe_pixel("depth_lequal_far", 205, 65, 0, 255, 255);
    glDisable(GL_DEPTH_TEST);

    // Create 16x16 test textures
    GLuint tex_solid_gray = 0, tex_alpha_half = 0, tex_checker = 0, tex_red = 0;
    glGenTextures(1, &tex_solid_gray);
    glGenTextures(1, &tex_alpha_half);
    glGenTextures(1, &tex_checker);
    glGenTextures(1, &tex_red);

    static uint8_t buf[16 * 16 * 4];
    for (int i = 0; i < 16 * 16; ++i) {
        buf[i*4+0] = 128; buf[i*4+1] = 128; buf[i*4+2] = 128; buf[i*4+3] = 255;
    }
    glBindTexture(GL_TEXTURE_2D, tex_solid_gray);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 16, 16, 0, GL_RGBA, GL_UNSIGNED_BYTE, buf);

    for (int i = 0; i < 16 * 16; ++i) {
        buf[i*4+0] = 255; buf[i*4+1] = 0; buf[i*4+2] = 0; buf[i*4+3] = 255;
    }
    glBindTexture(GL_TEXTURE_2D, tex_red);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 16, 16, 0, GL_RGBA, GL_UNSIGNED_BYTE, buf);

    for (int y = 0; y < 16; ++y) {
        for (int x = 0; x < 16; ++x) {
            const int i = y * 16 + x;
            if (x < 8) { buf[i*4+0]=0; buf[i*4+1]=0; buf[i*4+2]=0; buf[i*4+3]=0; }
            else       { buf[i*4+0]=255; buf[i*4+1]=255; buf[i*4+2]=0; buf[i*4+3]=255; }
        }
    }
    glBindTexture(GL_TEXTURE_2D, tex_alpha_half);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 16, 16, 0, GL_RGBA, GL_UNSIGNED_BYTE, buf);

    for (int y = 0; y < 16; ++y) {
        for (int x = 0; x < 16; ++x) {
            const int i = y * 16 + x;
            const bool c = ((x >> 3) ^ (y >> 3)) & 1;
            buf[i*4+0] = c ? 255 : 0; buf[i*4+1] = c ? 255 : 255; buf[i*4+2] = c ? 255 : 0; buf[i*4+3] = 255;
        }
    }
    glBindTexture(GL_TEXTURE_2D, tex_checker);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 16, 16, 0, GL_RGBA, GL_UNSIGNED_BYTE, buf);

    // 4. Texture GL_MODULATE (x=340..460, y=40..160)
    glEnable(GL_TEXTURE_2D);
    glBindTexture(GL_TEXTURE_2D, tex_solid_gray);
    glTexEnvf(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
    glColor4f(1.0f, 0.5f, 0.0f, 1.0f);
    draw_quad(340, 40, 460, 160);
    probe_pixel("tex_modulate", 400, 100, 128, 64, 0);

    // 5. Texture GL_RGB_SCALE = 2.0 (x=500..620, y=40..160)
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_COMBINE);
    glTexEnvi(GL_TEXTURE_ENV, GL_COMBINE_RGB, GL_MODULATE);
    glTexEnvf(GL_TEXTURE_ENV, GL_RGB_SCALE, 2.0f);
    glColor4f(1.0f, 1.0f, 1.0f, 1.0f);
    draw_quad(500, 40, 620, 160);
    probe_pixel("tex_mod2x", 560, 100, 255, 255, 255);
    glTexEnvf(GL_TEXTURE_ENV, GL_RGB_SCALE, 1.0f);
    glTexEnvf(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);

    // 6. Large UV wrap [150..151] (x=660..780, y=40..160)
    glBindTexture(GL_TEXTURE_2D, tex_checker);
    glColor4f(1.0f, 1.0f, 1.0f, 1.0f);
    draw_quad(660, 40, 780, 160, 0.0f, 150.0f, 150.0f, 151.0f, 151.0f);
    probe_pixel("tex_uv_wrap_a", 690, 70, 0, 255, 0);
    probe_pixel("tex_uv_wrap_b", 750, 70, 255, 255, 255);

    // 7. Alpha test with texture alpha (x=20..140, y=220..340)
    glDisable(GL_TEXTURE_2D);
    glColor4f(0.0f, 0.0f, 1.0f, 1.0f);
    draw_quad(20, 220, 140, 340);
    glEnable(GL_TEXTURE_2D);
    glEnable(GL_ALPHA_TEST);
    glAlphaFunc(GL_GREATER, 0.5f);
    glBindTexture(GL_TEXTURE_2D, tex_alpha_half);
    glColor4f(1.0f, 1.0f, 1.0f, 1.0f);
    draw_quad(20, 220, 140, 340);
    glDisable(GL_ALPHA_TEST);
    probe_pixel("alpha_test_0",   50, 280, 0, 0, 255);
    probe_pixel("alpha_test_255", 110, 280, 255, 255, 0);

    // 8. Alpha blend SRC_ALPHA, 1-SRC_ALPHA (x=180..300, y=220..340)
    glDisable(GL_TEXTURE_2D);
    glColor4f(1.0f, 0.0f, 0.0f, 1.0f);
    draw_quad(180, 220, 300, 340);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glColor4f(0.0f, 0.0f, 1.0f, 0.5f);
    draw_quad(180, 220, 300, 340);
    probe_pixel("blend_alpha", 240, 280, 128, 0, 128);

    // 9. Blend 2x lightmap GL_DST_COLOR, GL_SRC_COLOR (x=340..460, y=220..340)
    glDisable(GL_BLEND);
    glEnable(GL_TEXTURE_2D);
    glBindTexture(GL_TEXTURE_2D, tex_solid_gray);
    glColor4f(1.0f, 1.0f, 1.0f, 1.0f);
    draw_quad(340, 220, 460, 340);
    glEnable(GL_BLEND);
    glBlendFunc(GL_DST_COLOR, GL_SRC_COLOR);
    draw_quad(340, 220, 460, 340);
    glDisable(GL_BLEND);
    probe_pixel("blend_mul2x", 400, 280, 128, 128, 128);

    // 10. Multitexture GL_TEXTURE0 (red) + GL_TEXTURE1 (gray 0.5 * 2.0) (x=500..620, y=220..340)
    glActiveTexture(GL_TEXTURE0);
    glEnable(GL_TEXTURE_2D);
    glBindTexture(GL_TEXTURE_2D, tex_red);
    glTexEnvf(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
    glActiveTexture(GL_TEXTURE1);
    glEnable(GL_TEXTURE_2D);
    glBindTexture(GL_TEXTURE_2D, tex_solid_gray);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_COMBINE);
    glTexEnvi(GL_TEXTURE_ENV, GL_COMBINE_RGB, GL_MODULATE);
    glTexEnvf(GL_TEXTURE_ENV, GL_RGB_SCALE, 2.0f);
    glBegin(GL_QUADS);
    glMultiTexCoord2f(GL_TEXTURE0, 0, 0); glMultiTexCoord2f(GL_TEXTURE1, 0, 0); glVertex2f(500, 220);
    glMultiTexCoord2f(GL_TEXTURE0, 1, 0); glMultiTexCoord2f(GL_TEXTURE1, 1, 0); glVertex2f(620, 220);
    glMultiTexCoord2f(GL_TEXTURE0, 1, 1); glMultiTexCoord2f(GL_TEXTURE1, 1, 1); glVertex2f(620, 340);
    glMultiTexCoord2f(GL_TEXTURE0, 0, 1); glMultiTexCoord2f(GL_TEXTURE1, 0, 1); glVertex2f(500, 340);
    glEnd();
    glActiveTexture(GL_TEXTURE1);
    glDisable(GL_TEXTURE_2D);
    glActiveTexture(GL_TEXTURE0);
    glTexEnvf(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
    probe_pixel("multitex_lm2x", 560, 280, 255, 0, 0);

    // 11. Frustum clipping (huge triangle extending [-4000..+4000] around x=660..780, y=220..340)
    glDisable(GL_TEXTURE_2D);
    glEnable(GL_SCISSOR_TEST);
    glScissor(660, 220, 120, 120);
    glColor4f(0.0f, 1.0f, 1.0f, 1.0f);
    glBegin(GL_TRIANGLES);
    glVertex2f(-4000.0f, -4000.0f);
    glVertex2f( 5000.0f, -4000.0f);
    glVertex2f(  720.0f,  5000.0f);
    glEnd();
    glDisable(GL_SCISSOR_TEST);
    probe_pixel("clip_scissor", 720, 280, 0, 255, 255);
    probe_pixel("clip_scissor_out", 650, 280, 51, 102, 153);

    // 12. Backface culling (x=20..140, y=400..520)
    glEnable(GL_CULL_FACE);
    glCullFace(GL_BACK);
    glFrontFace(GL_CCW);
    glColor3f(0.0f, 1.0f, 0.0f);
    draw_quad(20, 400, 140, 520); // CCW -> drawn green
    glColor3f(1.0f, 0.0f, 0.0f);
    glBegin(GL_QUADS); // CW -> culled
    glVertex2f(20, 400); glVertex2f(20, 520); glVertex2f(140, 520); glVertex2f(140, 400);
    glEnd();
    glDisable(GL_CULL_FACE);
    probe_pixel("cull_back", 80, 460, 0, 255, 0);

    // 13. Viewmodel glDepthRange(0, 0.3) over world (x=180..300, y=400..520)
    glEnable(GL_DEPTH_TEST);
    glDepthMask(GL_TRUE);
    glDepthFunc(GL_LEQUAL);
    glClear(GL_DEPTH_BUFFER_BIT);
    glDepthRange(0.0, 1.0);
    glColor3f(1.0f, 0.0f, 0.0f); draw_quad(180, 400, 300, 520, 0.0f); // z=0.5 in [0..1]
    glDepthRange(0.0, 0.3);
    glColor3f(0.0f, 0.5f, 1.0f); draw_quad(180, 400, 300, 520, -0.5f); // NDC z=+0.5 -> 0.225 < 0.5
    glDepthRange(0.0, 1.0);
    glDisable(GL_DEPTH_TEST);
    probe_pixel("depth_range_vm", 240, 460, 0, 128, 255);

    // 14. glDrawElements vertex array (x=340..460, y=400..520)
    static const GLfloat verts[8] = {340, 400, 460, 400, 460, 520, 340, 520};
    static const GLushort idx[6]  = {0, 1, 2, 0, 2, 3};
    glEnableClientState(GL_VERTEX_ARRAY);
    glVertexPointer(2, GL_FLOAT, 0, verts);
    glColor3f(1.0f, 0.5f, 0.0f);
    glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, idx);
    glDisableClientState(GL_VERTEX_ARRAY);
    probe_pixel("draw_elements", 400, 460, 255, 128, 0);

    if (dump_path) dump_ppm(dump_path, W, H);
    glSwapBuffers(false);
    printf("[gltest] SUMMARY: %d passed, %d failed\n", g_pass, g_fail);
    glDestroyContext();
    return (g_fail == 0) ? 0 : 1;
}
