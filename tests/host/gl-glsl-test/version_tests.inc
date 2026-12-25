// Versions: what the table asks of the device, requests for a context, strings and lists, the GLSL versions taken
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

uint32_t version_with(uint32_t abi::PipeCaps::*cap, uint32_t v) {
    GlContext& g = ctx();
    const uint32_t keep = g.pipe_caps.*cap, caps = g.caps, dev_ = g.device_version;
    g.pipe_caps.*cap = v, g.caps |= abi::kDrmCapPipeHw, g.device_version = 0;
    const uint32_t got = device_version();
    g.pipe_caps.*cap = keep, g.caps = caps, g.device_version = dev_;
    CHECK(take_err() == GL_NO_ERROR);
    return got;
}

bool version_compiles(const std::string& src) {
    const GLuint s = glCreateShader(GL_VERTEX_SHADER);
    const char* t = src.c_str();
    glShaderSource(s, 1, &t, nullptr), glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok), glDeleteShader(s);
    return ok;
}

void test_versions() {
    GlContext& g = ctx();
    const uint32_t full = g.version;
    CHECK(full == (g_fmt_caps ? 46u : 32u));
    using C = abi::PipeCaps;
    CHECK(version_with(&C::sample_counts, 1u) == 21u);
    CHECK(version_with(&C::sample_counts, 3u) == 21u);
    { // the device's user clip planes: GL_MAX_CLIP_PLANES, planes beyond it are no enum (GL 2.1 section 2.12)
        const uint32_t keep = g.pipe_caps.max_clip_distances;
        g.pipe_caps.max_clip_distances = 6;
        GLint n = 0;
        glGetIntegerv(GL_MAX_CLIP_PLANES, &n);
        CHECK(n == 6);
        glEnable(GL_CLIP_PLANE0 + 5), glDisable(GL_CLIP_PLANE0 + 5);
        CHECK(take_err() == GL_NO_ERROR);
        glEnable(GL_CLIP_PLANE0 + 6);
        CHECK(take_err() == GL_INVALID_ENUM);
        const GLdouble eq[4] = {1, 0, 0, 0};
        glClipPlane(GL_CLIP_PLANE0 + 6, eq);
        CHECK(take_err() == GL_INVALID_ENUM);
        g.pipe_caps.max_clip_distances = 0;
        glGetIntegerv(GL_MAX_CLIP_PLANES, &n);
        CHECK(n == 8);
        g.pipe_caps.max_clip_distances = keep;
    }
    if (g_fmt_caps) {
        CHECK(version_with(&C::max_tex_size, 8192u) == 40u);
        CHECK(version_with(&C::max_tex_size, 16384u) == 46u);
        CHECK(version_with(&C::max_layers, 2047u) == 40u);
        CHECK(version_with(&C::max_layers, 512u) == 40u);
        CHECK(version_with(&C::timer_bits, 0u) == 32u);
        CHECK(version_with(&C::max_texel_buffer, 65535u) == 30u);
        CHECK(version_with(&C::features2, g.pipe_caps.features2 & ~abi::kPipeFeat2TargetReads) == 44u);
        CHECK(version_with(&C::features2, g.pipe_caps.features2 & ~abi::kPipeFeat2MirrorClamp) == 43u);
        CHECK(version_with(&C::features2, g.pipe_caps.features2 & ~abi::kPipeFeat2ShaderPrecision) == 46u);
        CHECK(version_with(&C::features2, g.pipe_caps.features2 & ~abi::kPipeFeat2PipelineStats) == 45u);
        CHECK(version_with(&C::max_aniso, 8u) == 45u);
    }
    struct { VersionRequest want; uint32_t have, got; } const kReq[] = {
        {{1, 0, false, false}, 45, 45}, {{1, 0, true, false}, 45, 45}, {{2, 1, false, false}, 45, 45}, {{3, 0, false, true}, 45, 45},
        {{3, 1, false, false}, 45, 31}, {{3, 1, true, false}, 45, 31}, {{3, 1, false, true}, 45, 45}, {{3, 1, false, false}, 31, 31},
        {{3, 2, true, false}, 45, 45}, {{3, 3, true, false}, 45, 45}, {{3, 3, false, false}, 45, 45}, {{4, 5, true, true}, 45, 45},
        {{4, 6, true, false}, 45, 0}, {{4, 5, true, false}, 44, 0}, {{3, 3, true, false}, 32, 0}, {{3, 4, true, false}, 45, 0},
        {{1, 6, false, false}, 45, 0}, {{2, 2, false, false}, 45, 0}, {{4, 7, true, false}, 45, 0}, {{5, 0, true, false}, 45, 0},
        {{0, 1, false, false}, 45, 0}, {{-1, 0, false, false}, 45, 0}, {{3, -1, false, false}, 45, 0}, {{1, 6, false, false}, 15, 0},
        {{1, 5, false, false}, 15, 15}, {{2, 0, false, false}, 15, 0}, {{3, 10, true, false}, 45, 0}, {{4, 6, true, false}, 46, 46}, {{3, 3, true, false}, 46, 46},
    };
    for (const auto& r : kReq) {
        g.version = r.have;
        CHECK(choose_version(r.want) == (r.got != 0));
        if (r.got) CHECK(g.version == r.got && g.fwd_compat == (r.want.forward && r.want.major >= 3));
    }
    auto str = [](const GLubyte* s) { return std::string(s ? reinterpret_cast<const char*>(s) : "(null)"); };
    auto num = [] { GLint n = 0; glGetIntegerv(GL_NUM_SHADING_LANGUAGE_VERSIONS, &n); return n; };
    const bool core = g.core;
    for (const uint32_t v : {full, 31u}) {
        g.version = v, g.fwd_compat = false;
        GLint maj = 0, min = 0, mask = 0;
        glGetIntegerv(GL_MAJOR_VERSION, &maj), glGetIntegerv(GL_MINOR_VERSION, &min);
        CHECK(uint32_t(maj * 10 + min) == v);
        CHECK(str(glGetString(GL_VERSION)) == std::to_string(maj) + "." + std::to_string(min) + " krnl-gl");
        glGetIntegerv(GL_CONTEXT_PROFILE_MASK, &mask);
        CHECK(take_err() == (v >= 32 ? GL_NO_ERROR : GL_INVALID_ENUM));
        const std::string glsl = str(glGetString(GL_SHADING_LANGUAGE_VERSION)), digits = glsl.substr(0, 1) + glsl.substr(2);
        CHECK(glsl == (v == 46 ? "4.60" : v == 32 ? "1.50" : "1.40"));
        for (const bool c : {false, true}) {
            g.core = c;
            CHECK(str(glGetStringi(GL_SHADING_LANGUAGE_VERSION, 0)) == digits + (v == 31 ? "" : c ? " core" : " compatibility"));
            const int n = num();
            bool es = false, es3 = false, first = false;
            for (int i = 0; i < n; ++i) {
                const std::string t = str(glGetStringi(GL_SHADING_LANGUAGE_VERSION, GLuint(i)));
                es |= t == "100", es3 |= t == "310 es", first |= t.empty();
                CHECK(version_compiles((t.empty() ? "" : "#version " + t + "\n") + "void main() { gl_Position = vec4(0.0); }"));
            }
            CHECK(es && first && es3 == g_fmt_caps);
            CHECK(take_err() == GL_NO_ERROR);
            CHECK(!glGetStringi(GL_SHADING_LANGUAGE_VERSION, GLuint(n)) && take_err() == GL_INVALID_VALUE);
        }
        g.core = core;
    }
    CHECK(!glGetStringi(GL_VERSION, 0) && take_err() == GL_INVALID_ENUM);
    g.version = full;
    GLint v = 0;
    glGetIntegerv(GL_MAX_VERTEX_ATTRIB_STRIDE, &v); CHECK(v >= 2048);
    glGetIntegerv(GL_COPY_READ_BUFFER_BINDING, &v); CHECK(take_err() == GL_NO_ERROR);
    const std::string body = "dvec2 d = dvec2(0.5lf); void main() { gl_Position = vec4(d, fma(d.x, d.y, 1.0lf), 1); }";
    CHECK(version_compiles("#version 400\n" + body) == g_fmt_caps);
    CHECK(!version_compiles("#version 330\n" + body));
    CHECK(version_compiles("#version 460\nvoid main() { gl_Position = vec4(0); }") == g_fmt_caps);
    CHECK(!version_compiles("#version 470\nvoid main() { gl_Position = vec4(0); }"));
}

// Read buffers of the window by every name, and attachments past the limit
void test_read_buffer_names() {
    GLuint f = 0;
    glGenFramebuffers(1, &f);
    for (const GLenum b : {GL_FRONT_AND_BACK, GL_FRONT, GL_LEFT, GL_FRONT_LEFT, GL_BACK, GL_BACK_LEFT, GL_NONE}) {
        GLint v = 0;
        glReadBuffer(b), glGetIntegerv(GL_READ_BUFFER, &v);
        CHECK(take_err() == GL_NO_ERROR && GLenum(v) == b);
    }
    glReadBuffer(GL_BACK);
    glBindFramebuffer(GL_FRAMEBUFFER, f);
    glReadBuffer(GL_FRONT_AND_BACK); CHECK(take_err() == GL_INVALID_OPERATION);
    for (const uint32_t i : {16u, 31u}) {
        glReadBuffer(GL_COLOR_ATTACHMENT0 + i); CHECK(take_err() == GL_INVALID_OPERATION);
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0 + i, GL_RENDERBUFFER, 0); CHECK(take_err() == GL_INVALID_OPERATION);
    }
    glReadBuffer(GL_COLOR_ATTACHMENT0 + 32); CHECK(take_err() == GL_INVALID_ENUM);
    glBindFramebuffer(GL_FRAMEBUFFER, 0), glDeleteFramebuffers(1, &f);
}

// Signed normalized integers: an exact zero and -1 twice since OpenGL 4.2, (2c + 1) / (2^b - 1) before
void test_signed_normalized() {
    auto& g = glint::ctx();
    const uint32_t full = g.version;
    for (const uint32_t v : {33u, 41u, 42u, 45u}) {
        g.version = v;
        const bool exact = v >= 42;
        GLfloat c[4], a[4];
        glColor4b(0, -128, 127, -127), glGetFloatv(GL_CURRENT_COLOR, c);
        CHECK(c[0] == (exact ? 0.0f : 1.0f / 255) && c[1] == -1.0f && c[2] == 1.0f && c[3] == (exact ? -1.0f : -253.0f / 255));
        glVertexAttribP4ui(3, GL_INT_2_10_10_10_REV, GL_TRUE, 0u | 0x200u << 10 | 0x1ffu << 20), glGetVertexAttribfv(3, GL_CURRENT_VERTEX_ATTRIB, a);
        CHECK(a[0] == (exact ? 0.0f : 1.0f / 1023) && a[1] == -1.0f && a[2] == 1.0f && a[3] == (exact ? 0.0f : 1.0f / 3));
        GLint i[4];
        glColor4f(0, -1, 1, 0.5f), glGetIntegerv(GL_CURRENT_COLOR, i);
        CHECK(i[0] == (exact ? 0 : -1) && i[1] == (exact ? -0x7fffffff : -0x7fffffff - 1) && i[2] == 0x7fffffff);
    }
    g.version = full, glColor4f(1, 1, 1, 1);
    CHECK(take_err() == GL_NO_ERROR);
}

// Every face of a cube map in a format the pipe cannot draw to
void test_cube_mips_cpu() {
    GLuint t = 0;
    glGenTextures(1, &t), glBindTexture(GL_TEXTURE_CUBE_MAP, t);
    for (GLenum f = 0; f < 6; ++f) {
        GLfloat px[16][3];
        for (auto& c : px) c[0] = float(f + 1), c[1] = 0, c[2] = float(6 - f);
        glTexImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X + f, 0, GL_RGB9_E5, 4, 4, 0, GL_RGB, GL_FLOAT, px);
    }
    glGenerateMipmap(GL_TEXTURE_CUBE_MAP);
    for (GLenum f = 0; f < 6; ++f)
        for (GLint l = 1; l < 3; ++l) {
            GLfloat px[4][4] = {};
            glGetTexImage(GL_TEXTURE_CUBE_MAP_POSITIVE_X + f, l, GL_RGBA, GL_FLOAT, px);
            CHECK(px[0][0] == float(f + 1) && px[0][1] == 0 && px[0][2] == float(6 - f));
        }
    glDeleteTextures(1, &t);
    CHECK(take_err() == GL_NO_ERROR);
}
