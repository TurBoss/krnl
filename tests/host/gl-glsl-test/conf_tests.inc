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
    // RGBA8: 0.5 and 0.5015 are both 128; without alpha bits 8 as on common hardware, more than the 2 of the minimum
    const Case cs[] = {{GL_RGBA8, GL_EQUAL, 0.5f, 0.5015f, true},    {GL_RGBA8, GL_GREATER, 0.5f, 0.5015f, false},
                       {GL_RGBA8, GL_LEQUAL, 0.5f, 0.5015f, true},   {GL_RGBA8, GL_NOTEQUAL, 0.5f, 0.5015f, false},
                       {GL_RGB8, GL_EQUAL, 0.5f, 0.5015f, true},     {GL_RGB8, GL_EQUAL, 0.5f, 0.6f, false},
                       {GL_RGB565, GL_GREATER, 0.5f, 0.6f, true},    {GL_RGB565, GL_GREATER, 0.5f, 0.5015f, false},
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

// Framebuffer object with one colour renderbuffer of ifmt (and a stencil one), 8x8; 0 when incomplete
static GLuint conf_fbo(GLenum ifmt, GLuint (&rb)[2], bool stencil = false) {
    GLuint fbo = 0;
    glGenFramebuffers(1, &fbo), glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    rb[0] = new_rb(ifmt, 8, 8), rb[1] = stencil ? new_rb(GL_DEPTH24_STENCIL8, 8, 8) : 0u;
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, rb[0]);
    if (stencil) glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, rb[1]);
    glViewport(0, 0, 8, 8);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE) return fbo;
    glBindFramebuffer(GL_FRAMEBUFFER, 0), glDeleteFramebuffers(1, &fbo), glDeleteRenderbuffers(2, rb);
    return 0;
}
static void conf_fbo_done(GLuint fbo, GLuint (&rb)[2]) {
    glBindFramebuffer(GL_FRAMEBUFFER, 0), glDeleteFramebuffers(1, &fbo), glDeleteRenderbuffers(rb[1] ? 2 : 1, rb);
    glViewport(0, 0, kW, kH);
}

// GL 4.6 section 18.2.8 and compatibility 18.2.7: floating-point buffers clamp to [0, 1] for signed integer types too,
// luminance is R + G + B before the clamp; stencil indices into signed types mask with 2^(n-1) - 1 (table 18.3)
void test_conf_read_pixels() {
    GLuint rb[2];
    if (const GLuint fbo = conf_fbo(GL_RGBA32F, rb)) {
        glClearColor(-0.5f, 0.8f, 0.0f, 1.0f), glClear(GL_COLOR_BUFFER_BIT);
        int8_t b[4] = {};
        glReadPixels(1, 1, 1, 1, GL_RGBA, GL_BYTE, b);
        CONF_CHECK(b[0] == 0 && b[1] == 102 && b[3] == 127, "float buffer as GL_BYTE: %d %d %d %d", b[0], b[1], b[2], b[3]);
        glClampColor(GL_CLAMP_READ_COLOR, GL_TRUE);
        float l = -1.0f;
        glReadPixels(1, 1, 1, 1, GL_LUMINANCE, GL_FLOAT, &l);
        CONF_CHECK(feq(l, 0.3f), "luminance of a float buffer, clamped: %g", l);
        glClampColor(GL_CLAMP_READ_COLOR, GL_FIXED_ONLY);
        glClearColor(0, 0, 0, 0);
        conf_fbo_done(fbo, rb);
    }
    if (const GLuint fbo = conf_fbo(GL_RGBA8, rb, true)) {
        glClearStencil(200), glClear(GL_STENCIL_BUFFER_BIT), glClearStencil(0);
        int8_t s8 = 0;
        int16_t s16 = 0;
        glReadPixels(1, 1, 1, 1, GL_STENCIL_INDEX, GL_BYTE, &s8);
        glReadPixels(1, 1, 1, 1, GL_STENCIL_INDEX, GL_SHORT, &s16);
        CONF_CHECK(s8 == 72 && s16 == 200, "stencil 200 as GL_BYTE %d, GL_SHORT %d", s8, s16);
        conf_fbo_done(fbo, rb);
    }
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

// GL 2.1 section 6.1.4: GetTexImage applies no pixel transfer
void test_conf_get_tex_image() {
    const uint8_t texel[4] = {100, 150, 200, 250};
    const GLuint t = conf_texel(texel);
    glPixelTransferf(GL_RED_SCALE, 0.5f), glPixelTransferf(GL_GREEN_BIAS, 0.25f);
    uint8_t got[4] = {};
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, got);
    glPixelTransferf(GL_RED_SCALE, 1.0f), glPixelTransferf(GL_GREEN_BIAS, 0.0f);
    CONF_CHECK(!memcmp(got, texel, 4), "GetTexImage with pixel transfer: %u %u %u %u", got[0], got[1], got[2], got[3]);
    glBindTexture(GL_TEXTURE_2D, 0), glDeleteTextures(1, &t);
    CHECK(take_err() == GL_NO_ERROR);
}

// GL 4.6 section 8.4.4: INTEGER formats with floating-point types are INVALID_OPERATION
void test_conf_int_float_type() {
    GLuint t = 0;
    glGenTextures(1, &t), glBindTexture(GL_TEXTURE_2D, t);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16UI, 1, 1, 0, GL_RGBA_INTEGER, GL_HALF_FLOAT, nullptr);
    CHECK(take_err() == GL_INVALID_OPERATION);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16UI, 1, 1, 0, GL_RGB_INTEGER, GL_UNSIGNED_INT_10F_11F_11F_REV, nullptr);
    CHECK(take_err() == GL_INVALID_OPERATION);
    glBindTexture(GL_TEXTURE_2D, 0), glDeleteTextures(1, &t);
}

// GL 2.1 section 4.3.3: CopyPixels involves no client memory, the swap byte pack and unpack modes do not apply
void test_conf_copy_pixels_swap() {
    GLuint rb[2];
    const GLuint fbo = conf_fbo(GL_RGBA8, rb);
    if (!fbo) return;
    glClearColor(0.2f, 0.4f, 0.6f, 0.8f), glClear(GL_COLOR_BUFFER_BIT), glClearColor(0, 0, 0, 0);
    glEnable(GL_SCISSOR_TEST), glScissor(4, 4, 4, 4), glClear(GL_COLOR_BUFFER_BIT), glDisable(GL_SCISSOR_TEST);
    for (int k = 0; k < 2; ++k) {
        glPixelStorei(k ? GL_UNPACK_SWAP_BYTES : GL_PACK_SWAP_BYTES, GL_TRUE);
        glWindowPos2i(4, 4), glCopyPixels(0, 0, 2, 2, GL_COLOR);
        glPixelStorei(k ? GL_UNPACK_SWAP_BYTES : GL_PACK_SWAP_BYTES, GL_FALSE);
        uint8_t c[4] = {}, e[4] = {};
        glReadPixels(0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, e);
        glReadPixels(5, 5, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, c);
        CONF_CHECK(!memcmp(c, e, 4), "CopyPixels with %s swap: %u %u %u %u, expect %u %u %u %u", k ? "unpack" : "pack", c[0], c[1], c[2],
                   c[3], e[0], e[1], e[2], e[3]);
        glClear(GL_COLOR_BUFFER_BIT); // the whole buffer black, the source too
        glClearColor(0.2f, 0.4f, 0.6f, 0.8f), glScissor(0, 0, 4, 4), glEnable(GL_SCISSOR_TEST), glClear(GL_COLOR_BUFFER_BIT);
        glDisable(GL_SCISSOR_TEST), glClearColor(0, 0, 0, 0);
    }
    conf_fbo_done(fbo, rb);
    CHECK(take_err() == GL_NO_ERROR);
}

// GL 4.6 section 17.4.3: a floating-point depth buffer is cleared by ClearBuffer with the value unclamped
void test_conf_clear_float_depth() {
    GLuint fbo = 0, rb[2];
    glGenFramebuffers(1, &fbo), glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    rb[0] = new_rb(GL_RGBA8, 8, 8), rb[1] = new_rb(GL_DEPTH_COMPONENT32F, 8, 8);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, rb[0]);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, rb[1]);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE) {
        glViewport(0, 0, 8, 8);
        const float d = 2.5f;
        glClearBufferfv(GL_DEPTH, 0, &d);
        float z = 0.0f;
        glReadPixels(1, 1, 1, 1, GL_DEPTH_COMPONENT, GL_FLOAT, &z);
        // ReadPixels clamps depth to [0, 1] itself (section 18.2.8): only a depth test sees 2.5
        glEnable(GL_DEPTH_TEST), glDepthFunc(GL_LESS), glEnable(GL_DEPTH_CLAMP);
        glClearColor(0, 0, 0, 0), glClear(GL_COLOR_BUFFER_BIT);
        glColor4f(1, 1, 1, 1);
        glBegin(GL_QUADS); // depth clamped to 1 (section 13.7): less than 2.5, not less than a clamped 1
        glVertex3f(-1, -1, 1.5f), glVertex3f(1, -1, 1.5f), glVertex3f(1, 1, 1.5f), glVertex3f(-1, 1, 1.5f);
        glEnd();
        glDisable(GL_DEPTH_TEST), glDisable(GL_DEPTH_CLAMP);
        uint8_t c[4] = {};
        glReadPixels(1, 1, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, c);
        CONF_CHECK(c[0] == 255 && z == 1.0f, "float depth cleared to 2.5: depth 1 drawn %u, read back %g", c[0], z);
    }
    glBindFramebuffer(GL_FRAMEBUFFER, 0), glDeleteFramebuffers(1, &fbo), glDeleteRenderbuffers(2, rb);
    glViewport(0, 0, kW, kH);
    CHECK(take_err() == GL_NO_ERROR);
}

// GL 4.6 section 17.4.3.1: ClearBuffer of a draw buffer that is NONE has no effect, the window's buffers included
void test_conf_clear_buffer_none() {
    GLint db = 0;
    glGetIntegerv(GL_DRAW_BUFFER, &db);
    glClearColor(0, 0, 0, 0), glClear(GL_COLOR_BUFFER_BIT);
    const float red[4] = {1, 0, 0, 1};
    glDrawBuffer(GL_NONE);
    glClearBufferfv(GL_COLOR, 0, red);
    glDrawBuffer(static_cast<GLenum>(db));
    glClearBufferfv(GL_COLOR, 1, red); // DRAW_BUFFER1 is NONE initially
    uint8_t c[4] = {1, 1, 1, 1};
    glReadPixels(2, 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, c);
    CONF_CHECK(c[0] == 0, "ClearBuffer of draw buffer NONE wrote red %u", c[0]);
    CHECK(take_err() == GL_NO_ERROR);
}

void test_conformance() {
    test_conf_alpha_test_fixed();
    test_conf_intensity_format();
    test_conf_read_pixels();
    test_conf_get_tex_image();
    test_conf_int_float_type();
    test_conf_copy_pixels_swap();
    test_conf_clear_float_depth();
    test_conf_clear_buffer_none();
}
