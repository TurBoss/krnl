// Run on krnl with the fixed-function pipe enabled, other graphics clients idle.
// SPDX-License-Identifier: GPL-2.0-only
#include "GL/gl.h"
#include "libc/stdio.h"

static void quad(float z) {
    glBegin(GL_QUADS);
    glTexCoord2f(0, 0); glVertex3f(-1, -1, z);
    glTexCoord2f(1, 0); glVertex3f(1, -1, z);
    glTexCoord2f(1, 1); glVertex3f(1, 1, z);
    glTexCoord2f(0, 1); glVertex3f(-1, 1, z);
    glEnd();
}

extern "C" int main() {
    if (!glCreateWindowContext(true, 640, 480)) return 1;
    int failures = 0;
    auto pixel = [&](const char* label, unsigned r, unsigned g, unsigned b) {
        unsigned char px[4]{};
        glReadPixels(160, 120, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
        const unsigned err = glGetError();
        const bool ok = !err && px[0] == r && px[1] == g && px[2] == b;
        printf("%s %s rgb=%u,%u,%u error=%x\n", ok ? "PASS" : "FAIL", label, px[0], px[1], px[2], err);
        if (!ok) ++failures;
    };
    glClearColor(0, 0, 1, 1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    pixel("clear", 0, 0, 255);
    glEnable(GL_DEPTH_TEST);
    glColor3f(1, 0, 0);
    quad(0);
    pixel("geometry", 255, 0, 0);
    glColor3f(0, 1, 0);
    quad(0.5f);
    pixel("occlusion", 255, 0, 0);
    quad(-0.5f);
    pixel("near", 0, 255, 0);
    glDisable(GL_DEPTH_TEST);
    glEnable(GL_CULL_FACE);
    glCullFace(GL_BACK);
    glFrontFace(GL_CCW);
    glColor3f(1, 0, 0);
    quad(0);
    pixel("front", 255, 0, 0);
    glFrontFace(GL_CW);
    glColor3f(0, 1, 0);
    quad(0);
    pixel("back", 255, 0, 0);
    glDisable(GL_CULL_FACE);
    glEnable(GL_NORMALIZE);
    glEnable(GL_COLOR_MATERIAL);
    glEnable(GL_LIGHTING);
    glEnable(GL_LIGHT0);
    const GLfloat sun[] = {0, 0, 1, 0};
    glLightfv(GL_LIGHT0, GL_POSITION, sun);
    glColor3f(1, 0, 0);
    glNormal3f(0, 0, 0.25f);
    quad(0);
    pixel("normalized-light", 255, 0, 0);
    glDisable(GL_NORMALIZE);
    quad(0);
    pixel("unnormalized-light", 115, 0, 0);
    glEnable(GL_NORMALIZE);
    glPushMatrix();
    glScalef(1, 1, -1);
    quad(0);
    pixel("ambient-only", 51, 0, 0);
    glPopMatrix();
    glNormal3f(4, 0, 3);
    quad(0);
    pixel("diffuse-light", 204, 0, 0);
    glDisable(GL_LIGHT0);
    glDisable(GL_LIGHTING);
    glDisable(GL_COLOR_MATERIAL);
    glDisable(GL_NORMALIZE);
    const unsigned char tex[] = {255,255,0,255, 0,0,255,255, 0,255,0,255, 255,0,0,255};
    GLuint name;
    glGenTextures(1, &name);
    glBindTexture(GL_TEXTURE_2D, name);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glEnable(GL_TEXTURE_2D);
    glColor3f(1, 1, 1);
    quad(0);
    pixel("sample", 255, 255, 0);
    glColor3f(1, 0, 1);
    quad(0);
    pixel("modulate", 255, 0, 0);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_COMBINE);
    glTexEnvi(GL_TEXTURE_ENV, GL_COMBINE_RGB, GL_MODULATE);
    glTexEnvf(GL_TEXTURE_ENV, GL_RGB_SCALE, 2.0f);
    glColor3f(0.25f, 0.125f, 0);
    quad(0);
    pixel("overbright", 128, 64, 0);
    glTexEnvf(GL_TEXTURE_ENV, GL_RGB_SCALE, 1.0f);
    const float constant[] = {0.25f, 0.5f, 0.75f, 1};
    glTexEnvfv(GL_TEXTURE_ENV, GL_TEXTURE_ENV_COLOR, constant);
    glTexEnvi(GL_TEXTURE_ENV, GL_SOURCE0_RGB, GL_CONSTANT);
    glTexEnvi(GL_TEXTURE_ENV, GL_COMBINE_RGB, GL_ADD_SIGNED);
    glColor3f(0.5f, 0.5f, 0.5f);
    quad(0);
    pixel("signed-add", 64, 128, 191);
    glTexEnvi(GL_TEXTURE_ENV, GL_COMBINE_RGB, GL_INTERPOLATE);
    glTexEnvi(GL_TEXTURE_ENV, GL_SOURCE2_RGB, GL_PRIMARY_COLOR);
    glColor4f(0, 0, 0, 0.5f);
    quad(0);
    pixel("interpolate", 32, 64, 96);
    glActiveTexture(GL_TEXTURE1);
    glMultiTexCoord2f(GL_TEXTURE1, 0.25f, 0.25f);
    glBindTexture(GL_TEXTURE_2D, name);
    glEnable(GL_TEXTURE_2D);
    quad(0);
    pixel("two-units", 32, 64, 0);
    glMultiTexCoord2f(GL_TEXTURE1, 0.75f, 0.25f);
    quad(0);
    pixel("second-uv", 0, 0, 96);
    glDisable(GL_TEXTURE_2D);
    glActiveTexture(GL_TEXTURE0);
    glDisable(GL_TEXTURE_2D);
    glClear(GL_COLOR_BUFFER_BIT);
    glEnable(GL_ALPHA_TEST);
    glAlphaFunc(GL_GREATER, 0.6f);
    glColor4f(1, 0, 0, 0.5f);
    quad(0);
    pixel("alpha-discard", 0, 0, 255);
    glAlphaFunc(GL_GREATER, 0.4f);
    quad(0);
    pixel("alpha-pass", 255, 0, 0);
    glDisable(GL_ALPHA_TEST);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glColor4f(0, 0, 1, 0.25f);
    quad(0);
    pixel("blend", 191, 0, 64);
    // Each 2x2 box contains one red, green, blue and yellow texel.
    // Exercise both direct rendering and the short final levels.
    unsigned char checker[16 * 16 * 4];
    for (unsigned i = 0; i < 256; ++i)
        for (unsigned j = 0; j < 4; ++j) checker[4*i+j] = tex[4*((i & 1) + ((i >> 3) & 2))+j];
    glTexParameteri(GL_TEXTURE_2D, GL_GENERATE_MIPMAP, GL_TRUE);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 16, 16, 0, GL_RGBA, GL_UNSIGNED_BYTE, checker);
    glTexParameteri(GL_TEXTURE_2D, GL_GENERATE_MIPMAP, GL_FALSE);
    for (unsigned l = 0; l <= 4; ++l) {
        unsigned char pixels[sizeof(checker)]{};
        glGetTexImage(GL_TEXTURE_2D, l, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        const unsigned err = glGetError();
        bool ok = !err;
        for (unsigned i = 0; i < (256u >> (2 * l)); ++i) {
            const auto* c = pixels + 4*i;
            if (!l) ok &= !__builtin_memcmp(c, checker + 4*i, 4);
            else ok &= c[0] == 128 && c[1] == 128 && c[2] == 64 && c[3] == 255;
        }
        printf("%s mip%u rgba=%u,%u,%u,%u error=%x\n", ok ? "PASS" : "FAIL", l,
               pixels[0], pixels[1], pixels[2], pixels[3], err);
        if (!ok) ++failures;
    }
    glDestroyContext();
    return failures ? 1 : 0;
}
