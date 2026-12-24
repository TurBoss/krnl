// libGL end to end: per-fragment, texture and pixel transfer results as the GL 4.6 text defines them
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#define CONF_CHECK(c, ...)                                                                                             \
    do {                                                                                                               \
        ++g_checks;                                                                                                    \
        if (!(c)) ++g_fail, std::printf("FAIL %s:%d: ", __FILE__, __LINE__), std::printf(__VA_ARGS__), std::printf("\n"); \
    } while (0)

// GL 4.6 compatibility section 17.3.2: with a fixed-point draw buffer 0 the reference value and the fragment alpha
// are compared after the conversion to its b alpha bits (at least 2); floating-point buffers compare as they are
void test_conf_alpha_test_fixed() {
    const GLuint pr = program("void main() { gl_Position = gl_Vertex; }", "uniform float a; void main() { gl_FragColor = vec4(1.0, 1.0, 1.0, a); }");
    const GLint ua = glGetUniformLocation(pr, "a");
    GLuint fbo = 0;
    glGenFramebuffers(1, &fbo), glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glViewport(0, 0, 4, 4);
    struct Case {
        GLenum ifmt, func;
        float ref, alpha;
        bool pass;
    };
    // RGBA8: 0.5 and 0.5015 are both 128; RGB8 has no alpha, 2 bits: 0.5 and 0.6 are both 2, 0.4 is 1
    const Case cs[] = {{GL_RGBA8, GL_EQUAL, 0.5f, 0.5015f, true},    {GL_RGBA8, GL_GREATER, 0.5f, 0.5015f, false},
                       {GL_RGBA8, GL_LEQUAL, 0.5f, 0.5015f, true},   {GL_RGBA8, GL_NOTEQUAL, 0.5f, 0.5015f, false},
                       {GL_RGB8, GL_EQUAL, 0.5f, 0.6f, true},        {GL_RGB8, GL_EQUAL, 0.5f, 0.4f, false},
                       {GL_RGBA32F, GL_EQUAL, 0.5f, 0.5015f, false}, {GL_RGBA32F, GL_GREATER, 0.5f, 0.5015f, true}};
    for (int prog = 0; prog < 2; ++prog)
        for (const Case& c : cs) {
            const GLuint rb = new_rb(c.ifmt, 4, 4);
            glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, rb);
            CHECK(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
            glClearColor(0, 0, 0, 0), glClear(GL_COLOR_BUFFER_BIT);
            glEnable(GL_ALPHA_TEST), glAlphaFunc(c.func, c.ref);
            if (prog) glUseProgram(pr), glUniform1f(ua, c.alpha);
            else glColor4f(1, 1, 1, c.alpha);
            glBegin(GL_QUADS);
            glVertex2f(-1, -1), glVertex2f(1, -1), glVertex2f(1, 1), glVertex2f(-1, 1);
            glEnd();
            glUseProgram(0), glDisable(GL_ALPHA_TEST), glAlphaFunc(GL_ALWAYS, 0);
            float p[4] = {};
            glReadPixels(1, 1, 1, 1, GL_RGBA, GL_FLOAT, p);
            CONF_CHECK((p[0] == 1.0f) == c.pass, "alpha test %s 0x%x func 0x%x ref %g alpha %g: red %g", prog ? "program" : "fixed",
                   c.ifmt, c.func, c.ref, c.alpha, p[0]);
            glDeleteRenderbuffers(1, &rb);
        }
    glBindFramebuffer(GL_FRAMEBUFFER, 0), glDeleteFramebuffers(1, &fbo), glDeleteProgram(pr);
    glViewport(0, 0, kW, kH), glColor4f(1, 1, 1, 1);
    CHECK(take_err() == GL_NO_ERROR);
}

// 1x1 RGBA8 texture of the given texel, bound to GL_TEXTURE_2D
static GLuint conf_texel(const uint8_t (&texel)[4]) {
    GLuint t = 0;
    glGenTextures(1, &t), glBindTexture(GL_TEXTURE_2D, t);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, texel);
    return t;
}

// GL 2.1 table 3.6: GL_INTENSITY is no pixel format; GetTexImage writes nothing
void test_conf_intensity_format() {
    const uint8_t texel[4] = {100, 150, 200, 250};
    const GLuint t = conf_texel(texel);
    uint8_t got[16], guard[16];
    memset(got, 0xa5, sizeof(got)), memset(guard, 0xa5, sizeof(guard));
    glGetTexImage(GL_TEXTURE_2D, 0, GL_INTENSITY, GL_UNSIGNED_BYTE, got);
    CHECK(take_err() == GL_INVALID_ENUM && !memcmp(got, guard, sizeof(got)));
    glBindTexture(GL_TEXTURE_2D, 0), glDeleteTextures(1, &t);
}

void test_conformance() {
    test_conf_alpha_test_fixed();
    test_conf_intensity_format();
}
