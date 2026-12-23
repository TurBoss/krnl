// OpenGL 4.x extensions on cull distances, stencil textures and framebuffers without attachments: included by
// gl_glsl_test.cc inside its namespace
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

std::string link_log(std::initializer_list<std::pair<GLenum, const char*>> stages) {
    const GLuint p = glCreateProgram();
    for (const auto& s : stages) {
        const GLuint sh = glCreateShader(s.first);
        glShaderSource(sh, 1, &s.second, nullptr), glCompileShader(sh), glAttachShader(p, sh), glDeleteShader(sh);
    }
    GLint ok = 0;
    char log[512] = "";
    glLinkProgram(p), glGetProgramiv(p, GL_LINK_STATUS, &ok), glGetProgramInfoLog(p, sizeof(log), nullptr, log), glDeleteProgram(p);
    return ok ? "" : log[0] ? log : "failed";
}

// A 32 bit float target of w x h pixels
struct FloatTarget {
    GLuint tex = 0, fb = 0;
    int w, h;
    std::vector<float> px;
    FloatTarget(int w_, int h_) : w(w_), h(h_), px(size_t(w_ * h_) * 4) {
        glGenTextures(1, &tex), glBindTexture(GL_TEXTURE_2D, tex), glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, w, h, 0, GL_RGBA, GL_FLOAT, nullptr);
        glBindTexture(GL_TEXTURE_2D, 0), glGenFramebuffers(1, &fb), bind();
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0), glClearColor(0, 0, 0, 0);
    }
    void bind() { glBindFramebuffer(GL_FRAMEBUFFER, fb), glViewport(0, 0, w, h); }
    void read() { glReadPixels(0, 0, w, h, GL_RGBA, GL_FLOAT, px.data()); }
    const float* at(int x, int y) const { return &px[size_t(y * w + x) * 4]; }
    ~FloatTarget() { glBindFramebuffer(GL_FRAMEBUFFER, 0), glViewport(0, 0, kW, kH), glDeleteFramebuffers(1, &fb), glDeleteTextures(1, &tex); }
};

// The faces of cube maps are layers of glFramebufferTextureLayer (GL 4.5 section 9.2.8)
void test_cube_face_layers() {
    HwScope hw;
    GLuint t, fb;
    GLint v = 0;
    glGenTextures(1, &t), glBindTexture(GL_TEXTURE_CUBE_MAP, t);
    for (GLenum f = 0; f < 6; ++f) glTexImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X + f, 0, GL_RGBA8, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glGenFramebuffers(1, &fb), glBindFramebuffer(GL_FRAMEBUFFER, fb);
    for (GLint f = 0; f < 6; ++f) {
        CHECK_ERR(glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, t, 0, f), GL_NO_ERROR);
        glGetFramebufferAttachmentParameteriv(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_CUBE_MAP_FACE, &v);
        CHECK(GLenum(v) == GL_TEXTURE_CUBE_MAP_POSITIVE_X + GLenum(f) && glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
        glClearColor(float(f) / 5, 0, 0, 1), glClear(GL_COLOR_BUFFER_BIT);
    }
    for (GLint f = 0; f < 6; ++f) {
        uint8_t px[4] = {};
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_CUBE_MAP_POSITIVE_X + GLenum(f), t, 0), glReadPixels(1, 1, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
        CHECK(px[0] == f * 51);
    }
    CHECK_ERR(glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, t, 0, 6), GL_INVALID_VALUE);
    CHECK_ERR(glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, t, 0, -1), GL_INVALID_VALUE);
    glBindFramebuffer(GL_FRAMEBUFFER, 0), glDeleteFramebuffers(1, &fb), glDeleteTextures(1, &t), glClearColor(0, 0, 0, 0);
}

// --- GL_ARB_cull_distance -------------------------------------------------------------------------------------------
void test_cull_distance() {
    HwScope hw;
    CHECK(listed_ext("GL_ARB_cull_distance"));
    if (!listed_ext("GL_ARB_cull_distance")) return;
    GLint n[2] = {};
    glGetIntegerv(GL_MAX_CULL_DISTANCES, &n[0]), glGetIntegerv(GL_MAX_COMBINED_CLIP_AND_CULL_DISTANCES, &n[1]);
    CHECK(n[0] == 8 && n[1] == 8 && take_err() == GL_NO_ERROR);
#define CD "#version 130\n#extension GL_ARB_cull_distance : require\n"
#define CD15 "#version 150\n#extension GL_ARB_cull_distance : require\n"
    const auto vlog = [](const char* s) { return compile_log(GL_VERTEX_SHADER, s); };
    CHECK(vlog(CD "float a[gl_MaxCullDistances * 10 + gl_MaxCombinedClipAndCullDistances == 88 ? 1 : -1]; void main() { gl_Position = vec4(a[0]); }") == "");
    CHECK(vlog("#version 130\nvoid main() { gl_Position = vec4(0); gl_CullDistance[0] = 1; }").find("GL_ARB_cull_distance") != std::string::npos);
    CHECK(vlog("#version 130\nout float gl_CullDistance[2]; void main() { gl_Position = vec4(0); }").find("GL_ARB_cull_distance") != std::string::npos);
    CHECK(vlog("#version 120\n#extension GL_ARB_cull_distance : enable\nvoid main() { gl_CullDistance[0] = 1; }") != "");
    CHECK(compile_log(GL_GEOMETRY_SHADER, "#version 150\nlayout(points) in; layout(points, max_vertices = 1) out; void main() { gl_Position = vec4(gl_in[0].gl_CullDistance[0]); EmitVertex(); }")
              .find("GL_ARB_cull_distance") != std::string::npos);
    CHECK(vlog(CD "void main() { gl_CullDistance[8] = 1; }") != "" && vlog(CD "out float gl_CullDistance[9]; void main() {}") != "");
    CHECK(vlog(CD "void main() { for (int i = 0; i < 2; ++i) gl_CullDistance[i] = 1; }") != ""); // unsized
    CHECK(vlog(CD "out vec2 gl_CullDistance[2]; void main() {}") != "");
    CHECK(vlog(CD "out float gl_ClipDistance[5]; out float gl_CullDistance[4]; void main() {}").find("gl_MaxCombined") != std::string::npos);
    CHECK(vlog(CD "out float gl_ClipDistance[5]; out float gl_CullDistance[3]; void main() {}") == "");
    CHECK(compile_log(GL_FRAGMENT_SHADER, CD "void main() { gl_CullDistance[0] = 1; }") != "");
    const char* plain_fs = "#version 130\nout vec4 o; void main() { o = vec4(1); }";
    CHECK(link_log({{GL_VERTEX_SHADER, CD "void main() { gl_Position = vec4(0); gl_ClipDistance[4] = 1; gl_CullDistance[3] = 1; }"}, {GL_FRAGMENT_SHADER, plain_fs}})
              .find("gl_MaxCombined") != std::string::npos);
    CHECK(link_log({{GL_VERTEX_SHADER, CD "void main() { gl_Position = vec4(0); gl_ClipVertex = vec4(0); gl_CullDistance[0] = 1; }"}, {GL_FRAGMENT_SHADER, plain_fs}})
              .find("gl_ClipVertex and gl_CullDistance") != std::string::npos);
    CHECK(link_log({{GL_VERTEX_SHADER, CD "out float gl_CullDistance[2]; void main() { gl_Position = vec4(0); gl_CullDistance[0] = 1; }"},
                    {GL_FRAGMENT_SHADER, CD "in float gl_CullDistance[3]; void main() { gl_FragColor = vec4(gl_CullDistance[2]); }"}}).find("gl_CullDistance") != std::string::npos);
    // Eight columns of two rows: column i is drawn with the distances of case i at its three vertices
    const float kBad = __builtin_nanf("");
    const struct { float d[3][2]; float clip; bool drawn; } cases[8] = {
        {{{1, 1}, {1, 1}, {1, 1}}, 1, true},      {{{-1, 1}, {-1, 1}, {-1, 1}}, 1, false}, {{{1, -1}, {1, -1}, {1, -1}}, 1, false},
        {{{-1, 1}, {1, -1}, {1, 1}}, 1, true},    {{{-1, 1}, {-1, 1}, {0, 1}}, 1, true},   {{{-1, 1}, {1, -1}, {-1, -1}}, 1, true},
        {{{kBad, 1}, {-1, 1}, {kBad, 1}}, 1, false}, {{{1, 1}, {1, 1}, {1, 1}}, -1, false},
    };
    struct V { float p[4], d[2], clip; };
    std::vector<V> tri, pts, lines;
    for (int i = 0; i < 8; ++i) {
        const float x0 = -1 + float(i) / 4, x1 = x0 + 0.25f, pos[3][2] = {{x0, -1}, {x1, -1}, {x0, 3}}; // covers the left of the lower row
        for (int k = 0; k < 3; ++k) tri.push_back({{pos[k][0], pos[k][1], 0, 1}, {cases[i].d[k][0], cases[i].d[k][1]}, cases[i].clip});
        pts.push_back({{x0 + 0.125f, -0.5f, 0, 1}, {cases[i].d[0][0], cases[i].d[0][1]}, cases[i].clip});
        for (int k = 0; k < 2; ++k) lines.push_back({{k ? x1 : x0, -0.5f, 0, 1}, {cases[i].d[k][0], cases[i].d[k][1]}, cases[i].clip});
    }
    const char* vs = CD15 "in vec4 p; in vec2 d; in float c; out float gl_ClipDistance[3]; out float gl_CullDistance[5];\n"
                          "void main() { gl_Position = p; for (int i = 0; i < 5; ++i) gl_CullDistance[i] = 1.; gl_CullDistance[1] = d.x; gl_CullDistance[4] = d.y;\n"
                          " gl_ClipDistance[0] = -1.; gl_ClipDistance[1] = 1.; gl_ClipDistance[2] = c; }";
    const char* fs = CD15 "in float gl_CullDistance[5]; out vec4 o; void main() { o = vec4(1, gl_CullDistance[1], gl_CullDistance[4], gl_CullDistance[0]); }";
    const char* gs[3] = {
        CD15 "layout(triangles) in; layout(triangle_strip, max_vertices = 3) out; out float gl_CullDistance[5]; \n"
             "void main() { for (int i = 0; i < 3; ++i) { gl_Position = gl_in[i].gl_Position; for (int k = 0; k < 5; ++k) gl_CullDistance[k] = 1.; gl_CullDistance[1] = gl_in[i].gl_CullDistance[1];\n"
             " gl_CullDistance[4] = gl_in[i].gl_CullDistance[4];\n"
             " gl_ClipDistance[2] = gl_in[i].gl_ClipDistance[2]; EmitVertex(); } }",
        CD15 "layout(points) in; layout(points, max_vertices = 1) out; out float gl_CullDistance[5];\n"
             "void main() { gl_Position = gl_in[0].gl_Position; gl_CullDistance = float[5](1., gl_in[0].gl_CullDistance[1], 1., 1., gl_in[0].gl_CullDistance[4]); gl_ClipDistance[2] = gl_in[0].gl_ClipDistance[2]; EmitVertex(); }",
        CD15 "layout(lines) in; layout(line_strip, max_vertices = 2) out; out float gl_CullDistance[5];\n"
             "void main() { for (int i = 0; i < 2; ++i) { gl_Position = gl_in[i].gl_Position; gl_CullDistance = float[5](1., gl_in[i].gl_CullDistance[1], 1., 1., gl_in[i].gl_CullDistance[4]);\n"
             " gl_ClipDistance[2] = gl_in[i].gl_ClipDistance[2]; EmitVertex(); } }"};
    FloatTarget rt(32, 2);
    GLuint vao, vb;
    glGenVertexArrays(1, &vao), glBindVertexArray(vao), glGenBuffers(1, &vb), glBindBuffer(GL_ARRAY_BUFFER, vb);
    for (int i = 0; i < 3; ++i) glEnableVertexAttribArray(GLuint(i));
    glEnable(GL_CLIP_DISTANCE0 + 1), glEnable(GL_CLIP_DISTANCE0 + 2); // not the one that is negative everywhere
    const GLuint fsh = [&] { const GLuint s = glCreateShader(GL_FRAGMENT_SHADER); glShaderSource(s, 1, &fs, nullptr), glCompileShader(s); return s; }();
    auto build = [&](const char* g) {
        const GLuint p = glCreateProgram(), v = glCreateShader(GL_VERTEX_SHADER), s = g ? glCreateShader(GL_GEOMETRY_SHADER) : 0;
        glShaderSource(v, 1, &vs, nullptr), glCompileShader(v), glAttachShader(p, v), glAttachShader(p, fsh), glDeleteShader(v);
        if (g) glShaderSource(s, 1, &g, nullptr), glCompileShader(s), glAttachShader(p, s), glDeleteShader(s);
        glBindAttribLocation(p, 0, "p"), glBindAttribLocation(p, 1, "d"), glBindAttribLocation(p, 2, "c");
        GLint ok = 0;
        char log[1024] = "";
        glLinkProgram(p), glGetProgramiv(p, GL_LINK_STATUS, &ok), glGetProgramInfoLog(p, sizeof(log), nullptr, log);
        if (!ok) std::printf("  %s\n", log);
        CHECK(ok);
        return p;
    };
    const struct { GLenum prim; const std::vector<V>& v; int verts; } sets[3] = {{GL_TRIANGLES, tri, 3}, {GL_POINTS, pts, 1}, {GL_LINES, lines, 2}};
    for (int s = 0; s < 3; ++s)
        for (const bool geometry : {false, true}) {
            const GLuint p = build(geometry ? gs[s] : nullptr);
            glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(sets[s].v.size() * sizeof(V)), sets[s].v.data(), GL_STATIC_DRAW);
            glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, sizeof(V), nullptr), glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, sizeof(V), reinterpret_cast<void*>(16));
            glVertexAttribPointer(2, 1, GL_FLOAT, GL_FALSE, sizeof(V), reinterpret_cast<void*>(24));
            glUseProgram(p), glClear(GL_COLOR_BUFFER_BIT), glDrawArrays(sets[s].prim, 0, GLsizei(sets[s].v.size())), rt.read();
            for (int i = 0; i < 8; ++i) {
                bool any = false, reads = true;
                for (int x = 0; x < 4; ++x)
                    if (const float* px = rt.at(i * 4 + x, 0); px[0] == 1) any = true, reads &= px[3] == 1 && (i || (feq(px[1], 1) && feq(px[2], 1)));
                bool want = true; // every vertex negative or NaN in one distance, or clipped away
                for (int c = 0; c < 2; ++c) {
                    bool out = true;
                    for (int k = 0; k < sets[s].verts; ++k) out &= !(cases[i].d[k][c] >= 0);
                    want &= !out;
                }
                want &= cases[i].clip > 0;
                if (sets[s].verts == 3) CHECK(want == cases[i].drawn);
                if (any != want) std::printf("  primitive %04x, geometry %d, case %d: drawn %d\n", sets[s].prim, geometry, i, any);
                CHECK(any == want && reads);
            }
            glUseProgram(0), glDeleteProgram(p);
        }
    glDisable(GL_CLIP_DISTANCE0 + 1), glDisable(GL_CLIP_DISTANCE0 + 2);
    // Captured by transform feedback, also as single elements
    {
        const char* cap = CD "in vec4 p; void main() { gl_Position = p; gl_CullDistance[0] = p.x; gl_CullDistance[1] = 3.; gl_CullDistance[2] = 4.; gl_ClipDistance[0] = 7.; }";
        const GLuint p = glCreateProgram(), v = glCreateShader(GL_VERTEX_SHADER);
        glShaderSource(v, 1, &cap, nullptr), glCompileShader(v), glAttachShader(p, v), glDeleteShader(v), glBindAttribLocation(p, 0, "p");
        const char* names[] = {"gl_CullDistance", "gl_ClipDistance[0]"};
        glTransformFeedbackVaryings(p, 2, names, GL_INTERLEAVED_ATTRIBS), glLinkProgram(p);
        GLint ok = 0;
        glGetProgramiv(p, GL_LINK_STATUS, &ok); CHECK(ok);
        GLuint xb;
        glGenBuffers(1, &xb), glBindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER, 0, xb), glBufferData(GL_TRANSFORM_FEEDBACK_BUFFER, 64, nullptr, GL_STATIC_DRAW);
        glDisableVertexAttribArray(1), glDisableVertexAttribArray(2), glUseProgram(p), glEnable(GL_RASTERIZER_DISCARD);
        glBeginTransformFeedback(GL_POINTS), glDrawArrays(GL_POINTS, 0, 1), glEndTransformFeedback(), glDisable(GL_RASTERIZER_DISCARD);
        float out[4] = {};
        glGetBufferSubData(GL_TRANSFORM_FEEDBACK_BUFFER, 0, sizeof(out), out);
        CHECK(out[0] == lines[0].p[0] && out[1] == 3 && out[2] == 4 && out[3] == 7);
        glUseProgram(0), glDeleteProgram(p), glBindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER, 0, 0), glDeleteBuffers(1, &xb);
    }
    // Separable programs: all three stages apart
    {
        const std::string head = "#version 150\n#extension GL_ARB_separate_shader_objects : require\n#extension GL_ARB_explicit_attrib_location : require\n#extension GL_ARB_cull_distance : require\n";
        const std::string src[3] = {head + "layout(location = 0) in vec4 p; out gl_PerVertex { vec4 gl_Position; float gl_CullDistance[2]; }; void main() { gl_Position = p; gl_CullDistance[0] = 1.; gl_CullDistance[1] = -p.x; }",
                                    head + "layout(points) in; layout(points, max_vertices = 1) out; in gl_PerVertex { vec4 gl_Position; float gl_CullDistance[2]; } gl_in[]; out gl_PerVertex { vec4 gl_Position; float gl_CullDistance[2]; };\n"
                                           "void main() { gl_Position = gl_in[0].gl_Position; gl_CullDistance[0] = -gl_in[0].gl_CullDistance[1]; gl_CullDistance[1] = 1.; EmitVertex(); }",
                                    head + "out vec4 o; void main() { o = vec4(1); }"};
        const GLenum stage[3] = {GL_VERTEX_SHADER, GL_GEOMETRY_SHADER, GL_FRAGMENT_SHADER};
        const GLbitfield bit[3] = {GL_VERTEX_SHADER_BIT, GL_GEOMETRY_SHADER_BIT, GL_FRAGMENT_SHADER_BIT};
        GLuint prog[3], pl;
        glGenProgramPipelines(1, &pl), glBindProgramPipeline(pl);
        for (int i = 0; i < 3; ++i) {
            const char* s = src[i].c_str();
            GLint ok = 0;
            prog[i] = glCreateShaderProgramv(stage[i], 1, &s), glGetProgramiv(prog[i], GL_LINK_STATUS, &ok); CHECK(ok);
            glUseProgramStages(pl, bit[i], prog[i]);
        }
        glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(pts.size() * sizeof(V)), pts.data(), GL_STATIC_DRAW);
        for (const bool geometry : {true, false}) { // the right half is left with the geometry shader, the left one without
            glUseProgramStages(pl, GL_GEOMETRY_SHADER_BIT, geometry ? prog[1] : 0);
            glClear(GL_COLOR_BUFFER_BIT), glDrawArrays(GL_POINTS, 0, 8), rt.read();
            int half[2] = {};
            for (int x = 0; x < 32; ++x) half[x / 16] += rt.at(x, 0)[0] == 1;
            CHECK(half[geometry] == 4 && half[!geometry] == 0);
        }
        glBindProgramPipeline(0), glDeleteProgramPipelines(1, &pl);
        for (const GLuint p : prog) glDeleteProgram(p);
    }
    glBindVertexArray(0), glBindBuffer(GL_ARRAY_BUFFER, 0), glDeleteVertexArrays(1, &vao), glDeleteBuffers(1, &vb), glDeleteShader(fsh);
    // Without the feature
    const uint32_t f2 = ctx().pipe_caps.features2;
    ctx().pipe_caps.features2 &= ~abi::kPipeFeat2CullDistance, ctx().extensions.release();
    CHECK(!listed_ext("GL_ARB_cull_distance"));
    glGetIntegerv(GL_MAX_CULL_DISTANCES, n); CHECK(take_err() == GL_INVALID_ENUM);
    ctx().pipe_caps.features2 = f2, ctx().extensions.release();
    CHECK(take_err() == GL_NO_ERROR);
}

// --- GL_ARB_stencil_texturing ---------------------------------------------------------------------------------------
// CHECK as an expression
bool expect_(bool ok, const char* what, int line) {
    ++g_checks;
    if (!ok) ++g_fail, std::printf("FAIL gl45_tests.inc:%d: %s\n", line, what);
    return ok;
}
#define EXPECT(x) expect_(x, #x, __LINE__)
const char* const kFullVs = "#version 150\nvoid main() { gl_Position = vec4(gl_VertexID == 1 ? 3 : -1, gl_VertexID == 2 ? 3 : -1, 0, 1); }";
void full_tri() { glDrawArrays(GL_TRIANGLES, 0, 3); }

void test_stencil_texturing() {
    HwScope hw;
    CHECK(listed_ext("GL_ARB_stencil_texturing") == g_fmt_caps);
    if (!listed_ext("GL_ARB_stencil_texturing")) return;
    GLuint vao;
    glGenVertexArrays(1, &vao), glBindVertexArray(vao);
    const GLuint fetch = program(kFullVs, "#version 150\nuniform usampler2D s; uniform int l; out vec4 o; void main() { o = vec4(texelFetch(s, ivec2(gl_FragCoord.xy), l)); }", nullptr);
    const GLuint norm = program(kFullVs, "#version 150\nuniform usampler2D s; uniform float f; out vec4 o; void main() { o = vec4(texture(s, gl_FragCoord.xy / 4. + f)); }", nullptr);
    const GLuint depth = program(kFullVs, "#version 150\nuniform sampler2D s; out vec4 o; void main() { o = texelFetch(s, ivec2(gl_FragCoord.xy), 0); }", nullptr);
    const GLuint both = program(kFullVs, "#version 150\nuniform sampler2D d; uniform usampler2D s; out vec4 o; void main() { ivec2 p = ivec2(gl_FragCoord.xy); o = vec4(texelFetch(d, p, 0).r, texelFetch(s, p, 0).r, 0, 1); }", nullptr);
    const GLuint arr = program(kFullVs, "#version 150\nuniform usampler2DArray s; out vec4 o; void main() { o = vec4(texelFetch(s, ivec3(gl_FragCoord.xy, 1), 0)); }", nullptr);
    const GLuint msf = program(kFullVs, "#version 150\nuniform usampler2DMS s; uniform int n; out vec4 o; void main() { o = vec4(texelFetch(s, ivec2(gl_FragCoord.xy), n)); }", nullptr);
    const GLuint flat = program(kFullVs, "#version 150\nout vec4 o; void main() { o = vec4(1); }", nullptr);
    FloatTarget rt(4, 4);
    auto draw = [&](GLuint p) { rt.bind(), glUseProgram(p), glClearColor(9, 9, 9, 9), glClear(GL_COLOR_BUFFER_BIT), full_tri(), rt.read(); };
    auto all = [&](float r, float g, float b, float a) {
        for (int i = 0; i < 16; ++i)
            if (const float* c = rt.at(i % 4, i / 4); c[0] != r || c[1] != g || c[2] != b || c[3] != a)
                return std::printf("  pixel %d: %g %g %g %g\n", i, double(c[0]), double(c[1]), double(c[2]), double(c[3])), false;
        return true;
    };
    for (const GLenum ifmt : {GL_DEPTH24_STENCIL8, GL_DEPTH32F_STENCIL8}) {
        const bool wide = ifmt == GL_DEPTH32F_STENCIL8;
        struct Wide { float z; uint32_t s; };
        uint32_t px[4][16];
        Wide pw[4][16];
        for (uint32_t l = 0; l < 4; ++l)
            for (uint32_t i = 0; i < 16; ++i) px[l][i] = 0x80000000u | (i * 16 + 5 + l), pw[l][i] = {0.5f, 0xabcdef00u | (i * 16 + 5 + l)};
        const GLenum type = wide ? GL_FLOAT_32_UNSIGNED_INT_24_8_REV : GL_UNSIGNED_INT_24_8;
        auto data = [&](uint32_t l) { return wide ? static_cast<const void*>(pw[l]) : px[l]; };
        GLuint t;
        GLint v = 0;
        glGenTextures(1, &t), glBindTexture(GL_TEXTURE_2D, t);
        glTexImage2D(GL_TEXTURE_2D, 0, GLint(ifmt), 4, 4, 0, GL_DEPTH_STENCIL, type, data(0)), glTexImage2D(GL_TEXTURE_2D, 1, GLint(ifmt), 2, 2, 0, GL_DEPTH_STENCIL, type, data(1));
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 1);
        glGetTexParameteriv(GL_TEXTURE_2D, GL_DEPTH_STENCIL_TEXTURE_MODE, &v); CHECK(v == GL_DEPTH_COMPONENT);
        CHECK_ERR(glTexParameteri(GL_TEXTURE_2D, GL_DEPTH_STENCIL_TEXTURE_MODE, GL_DEPTH_STENCIL), GL_INVALID_ENUM);
        CHECK_ERR(glTexParameteri(GL_TEXTURE_2D, GL_DEPTH_STENCIL_TEXTURE_MODE, GL_STENCIL_INDEX), GL_NO_ERROR);
        glGetTexParameteriv(GL_TEXTURE_2D, GL_DEPTH_STENCIL_TEXTURE_MODE, &v); CHECK(v == GL_STENCIL_INDEX);
        glTexParameteri(GL_TEXTURE_2D, GL_DEPTH_TEXTURE_MODE, GL_ALPHA); // without effect on stencil
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST), glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        auto stencils = [&](float a) {
            for (int i = 0; i < 16; ++i)
                if (const float* c = rt.at(i % 4, i / 4); c[0] != float(i * 16 + 5) || c[1] != 0 || c[2] != 0 || c[3] != a)
                    return std::printf("  pixel %d: %g %g %g %g\n", i, double(c[0]), double(c[1]), double(c[2]), double(c[3])), false;
            return true;
        };
        draw(fetch), EXPECT(stencils(1));
        draw(norm), EXPECT(stencils(1));
        rt.bind(), glUseProgram(fetch), glUniform1i(glGetUniformLocation(fetch, "l"), 1), full_tri(), rt.read(), EXPECT(rt.at(1, 1)[0] == float(3 * 16 + 6)), glUniform1i(glGetUniformLocation(fetch, "l"), 0);
        // A comparison has no effect, the border is an integer
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_R_TO_TEXTURE), draw(fetch), EXPECT(stencils(1));
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_MODE, GL_NONE);
        // Incomplete with filters, also from sampler objects
        for (const GLenum p : {GL_TEXTURE_MAG_FILTER, GL_TEXTURE_MIN_FILTER}) {
            glTexParameteri(GL_TEXTURE_2D, p, GL_LINEAR), draw(norm), EXPECT(all(0, 0, 0, 1));
            glTexParameteri(GL_TEXTURE_2D, p, GL_NEAREST);
        }
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST_MIPMAP_LINEAR), draw(norm), EXPECT(all(0, 0, 0, 1));
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST_MIPMAP_NEAREST), draw(norm), EXPECT(stencils(1));
        GLuint so;
        glGenSamplers(1, &so), glBindSampler(0, so), draw(norm), EXPECT(all(0, 0, 0, 1));
        CHECK_ERR(glSamplerParameteri(so, GL_DEPTH_STENCIL_TEXTURE_MODE, GL_STENCIL_INDEX), GL_INVALID_ENUM);
        glSamplerParameteri(so, GL_TEXTURE_MIN_FILTER, GL_NEAREST), glSamplerParameteri(so, GL_TEXTURE_MAG_FILTER, GL_NEAREST), draw(norm), EXPECT(stencils(1));
        glBindSampler(0, 0), glDeleteSamplers(1, &so);
        const GLint sw[4] = {GL_ONE, GL_RED, GL_ALPHA, GL_GREEN};
        glTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_RGBA, sw), draw(fetch);
        CHECK(rt.at(2, 1)[0] == 1 && rt.at(2, 1)[1] == float(6 * 16 + 5) && rt.at(2, 1)[2] == 1 && rt.at(2, 1)[3] == 0);
        const GLint id[4] = {GL_RED, GL_GREEN, GL_BLUE, GL_ALPHA};
        glTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_RGBA, id), glTexParameteri(GL_TEXTURE_2D, GL_DEPTH_TEXTURE_MODE, GL_RED);
        glTexParameteri(GL_TEXTURE_2D, GL_DEPTH_STENCIL_TEXTURE_MODE, GL_DEPTH_COMPONENT), draw(depth);
        CHECK(feq(rt.at(0, 0)[0], 0.5f) && rt.at(0, 0)[1] == 0);
        // Both at once through a view with a mode of its own
        GLuint im[2];
        glGenTextures(2, im), glBindTexture(GL_TEXTURE_2D, im[0]), glTexStorage2D(GL_TEXTURE_2D, 1, ifmt, 4, 4);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 4, 4, GL_DEPTH_STENCIL, type, data(0)), glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST), glTextureView(im[1], GL_TEXTURE_2D, im[0], ifmt, 0, 1, 0, 1);
        glActiveTexture(GL_TEXTURE1), glBindTexture(GL_TEXTURE_2D, im[1]), glTexParameteri(GL_TEXTURE_2D, GL_DEPTH_STENCIL_TEXTURE_MODE, GL_STENCIL_INDEX);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST), glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST), glActiveTexture(GL_TEXTURE0);
        glUseProgram(both), glUniform1i(glGetUniformLocation(both, "s"), 1), draw(both);
        CHECK(feq(rt.at(3, 2)[0], 0.5f) && rt.at(3, 2)[1] == float(11 * 16 + 5));
        // What draws leave in the stencil buffer
        GLuint fb;
        glGenFramebuffers(1, &fb), glBindFramebuffer(GL_FRAMEBUFFER, fb), glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_TEXTURE_2D, t, 0);
        glDrawBuffer(GL_NONE), glReadBuffer(GL_NONE), EXPECT(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
        glClearStencil(0x21), glClear(GL_STENCIL_BUFFER_BIT), glEnable(GL_STENCIL_TEST), glStencilFunc(GL_ALWAYS, 0xc3, 0xff), glStencilOp(GL_KEEP, GL_KEEP, GL_REPLACE);
        glEnable(GL_SCISSOR_TEST), glScissor(0, 0, 2, 4), glUseProgram(flat), full_tri(), glDisable(GL_SCISSOR_TEST), glDisable(GL_STENCIL_TEST);
        glBindTexture(GL_TEXTURE_2D, t), glTexParameteri(GL_TEXTURE_2D, GL_DEPTH_STENCIL_TEXTURE_MODE, GL_STENCIL_INDEX), draw(fetch);
        CHECK(rt.at(1, 3)[0] == 0xc3 && rt.at(2, 0)[0] == 0x21);
        // Arrays
        GLuint a;
        glGenTextures(1, &a), glBindTexture(GL_TEXTURE_2D_ARRAY, a), glTexImage3D(GL_TEXTURE_2D_ARRAY, 0, GLint(ifmt), 4, 4, 2, 0, GL_DEPTH_STENCIL, type, nullptr);
        glTexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, 0, 0, 1, 4, 4, 1, GL_DEPTH_STENCIL, type, data(0));
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_NEAREST), glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_DEPTH_STENCIL_TEXTURE_MODE, GL_STENCIL_INDEX), draw(arr), EXPECT(stencils(1));
        // Multisampled: a sample mask leaves two samples as cleared
        GLuint ms, mc;
        glGenTextures(1, &ms), glBindTexture(GL_TEXTURE_2D_MULTISAMPLE, ms), glTexImage2DMultisample(GL_TEXTURE_2D_MULTISAMPLE, 4, ifmt, 4, 4, GL_TRUE);
        CHECK_ERR(glTexParameteri(GL_TEXTURE_2D_MULTISAMPLE, GL_DEPTH_STENCIL_TEXTURE_MODE, GL_STENCIL_INDEX), GL_NO_ERROR);
        glGenFramebuffers(1, &mc), glBindFramebuffer(GL_FRAMEBUFFER, mc), glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_TEXTURE_2D_MULTISAMPLE, ms, 0);
        glDrawBuffer(GL_NONE), glReadBuffer(GL_NONE), EXPECT(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
        glClear(GL_STENCIL_BUFFER_BIT), glEnable(GL_STENCIL_TEST), glEnable(GL_SAMPLE_MASK), glSampleMaski(0, 5), glUseProgram(flat), full_tri();
        glDisable(GL_SAMPLE_MASK), glDisable(GL_STENCIL_TEST), glSampleMaski(0, ~0u), glUseProgram(msf);
        for (int n = 0; n < 4; ++n) glUniform1i(glGetUniformLocation(msf, "n"), n), draw(msf), EXPECT(all(n & 1 ? 0x21 : 0xc3, 0, 0, 1));
        glBindFramebuffer(GL_FRAMEBUFFER, 0), glDeleteFramebuffers(1, &fb), glDeleteFramebuffers(1, &mc);
        for (const GLuint x : {t, im[0], im[1], a, ms}) glDeleteTextures(1, &x);
        glStencilFunc(GL_ALWAYS, 0, ~0u), glStencilOp(GL_KEEP, GL_KEEP, GL_KEEP), glClearStencil(0);
    }
    // Only for images with both
    GLuint t;
    const float z[4] = {0.25f, 0.25f, 0.25f, 0.25f};
    glGenTextures(1, &t), glBindTexture(GL_TEXTURE_2D, t), glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT24, 2, 2, 0, GL_DEPTH_COMPONENT, GL_FLOAT, z);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST), glTexParameteri(GL_TEXTURE_2D, GL_DEPTH_STENCIL_TEXTURE_MODE, GL_STENCIL_INDEX), draw(depth);
    CHECK(feq(rt.at(0, 0)[0], 0.25f));
    glDeleteTextures(1, &t), glUseProgram(0), glBindVertexArray(0), glDeleteVertexArrays(1, &vao);
    for (const GLuint p : {fetch, norm, depth, both, arr, msf, flat}) glDeleteProgram(p);
    CHECK(take_err() == GL_NO_ERROR);
}

// --- GL_ARB_framebuffer_no_attachments ------------------------------------------------------------------------------
// Passed samples of a full-screen triangle
GLuint passed(GLuint q) {
    GLuint n = ~0u;
    glBeginQuery(GL_SAMPLES_PASSED, q), full_tri(), glEndQuery(GL_SAMPLES_PASSED), glGetQueryObjectuiv(q, GL_QUERY_RESULT, &n);
    return n;
}
void passed_(GLuint q, GLuint want, int line) {
    const GLuint n = passed(q);
    if (n != want) std::printf("  line %d: %u samples, want %u\n", line, n, want);
    CHECK(n == want);
}
#define PASSED(want) passed_(q, GLuint(want), __LINE__)

void no_attachments() {
    CHECK(listed_ext("GL_ARB_framebuffer_no_attachments"));
    if (!listed_ext("GL_ARB_framebuffer_no_attachments")) return;
    GLuint vao, q, fb;
    GLint v = -1, lim[4] = {}, have[4] = {};
    glGenVertexArrays(1, &vao), glBindVertexArray(vao), glGenQueries(1, &q);
    const GLenum kLim[4] = {GL_MAX_FRAMEBUFFER_WIDTH, GL_MAX_FRAMEBUFFER_HEIGHT, GL_MAX_FRAMEBUFFER_LAYERS, GL_MAX_FRAMEBUFFER_SAMPLES};
    const GLenum kTex[4] = {GL_MAX_TEXTURE_SIZE, GL_MAX_TEXTURE_SIZE, GL_MAX_ARRAY_TEXTURE_LAYERS, GL_MAX_SAMPLES};
    const GLenum kDef[5] = {GL_FRAMEBUFFER_DEFAULT_WIDTH, GL_FRAMEBUFFER_DEFAULT_HEIGHT, GL_FRAMEBUFFER_DEFAULT_LAYERS, GL_FRAMEBUFFER_DEFAULT_SAMPLES,
                            GL_FRAMEBUFFER_DEFAULT_FIXED_SAMPLE_LOCATIONS};
    const GLenum kTargets[3] = {GL_FRAMEBUFFER, GL_DRAW_FRAMEBUFFER, GL_READ_FRAMEBUFFER};
    for (int i = 0; i < 4; ++i) glGetIntegerv(kLim[i], &lim[i]), glGetIntegerv(kTex[i], &have[i]), EXPECT(lim[i] > 0 && lim[i] >= have[i]);
    // Errors and values
    for (const GLenum p : kDef) {
        CHECK_ERR(glFramebufferParameteri(GL_FRAMEBUFFER, p, 1), GL_INVALID_OPERATION);
        CHECK_ERR(glGetFramebufferParameteriv(GL_FRAMEBUFFER, p, &v), GL_INVALID_OPERATION);
        CHECK_ERR(glNamedFramebufferParameteri(0, p, 1), GL_INVALID_OPERATION);
        CHECK_ERR(glGetNamedFramebufferParameteriv(0, p, &v), GL_INVALID_OPERATION);
    }
    glGenFramebuffers(1, &fb), glBindFramebuffer(GL_FRAMEBUFFER, fb);
    CHECK_ERR(glFramebufferParameteri(GL_TEXTURE_2D, GL_FRAMEBUFFER_DEFAULT_WIDTH, 1), GL_INVALID_ENUM);
    CHECK_ERR(glFramebufferParameteri(GL_FRAMEBUFFER, GL_SAMPLES, 1), GL_INVALID_ENUM);
    CHECK_ERR(glGetFramebufferParameteriv(GL_TEXTURE_2D, GL_FRAMEBUFFER_DEFAULT_WIDTH, &v), GL_INVALID_ENUM);
    CHECK_ERR(glGetFramebufferParameteriv(GL_FRAMEBUFFER, GL_TEXTURE_2D, &v), GL_INVALID_ENUM);
    for (int i = 0; i < 5; ++i) {
        CHECK_ERR(glGetFramebufferParameteriv(GL_FRAMEBUFFER, kDef[i], &v), GL_NO_ERROR); CHECK(v == 0);
        for (const GLenum t : kTargets) {
            if (i < 4) {
                CHECK_ERR(glFramebufferParameteri(t, kDef[i], -1), GL_INVALID_VALUE);
                CHECK_ERR(glFramebufferParameteri(t, kDef[i], lim[i] + 1), GL_INVALID_VALUE);
                CHECK_ERR(glFramebufferParameteri(t, kDef[i], lim[i]), GL_NO_ERROR);
                glGetFramebufferParameteriv(t, kDef[i], &v); CHECK(v == lim[i]);
            }
            glFramebufferParameteri(t, kDef[i], 1), glGetFramebufferParameteriv(t, kDef[i], &v); CHECK(v == 1);
        }
        glNamedFramebufferParameteri(fb, kDef[i], 0), glGetNamedFramebufferParameteriv(fb, kDef[i], &v); CHECK(v == 0);
    }
    // Complete with both sizes
    CHECK(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_INCOMPLETE_MISSING_ATTACHMENT);
    glFramebufferParameteri(GL_FRAMEBUFFER, GL_FRAMEBUFFER_DEFAULT_WIDTH, 40);
    {
        GLint n = -1, want = -2, db = -1;
        glGetFramebufferParameteriv(GL_DRAW_FRAMEBUFFER, GL_SAMPLES, &n), glGetIntegerv(GL_SAMPLES, &want);
        CHECK(n == want && glGetError() == GL_NO_ERROR);
        const GLuint was = ctx().bound_fbo;
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glGetFramebufferParameteriv(GL_READ_FRAMEBUFFER, GL_DOUBLEBUFFER, &db); // also the window has these
        CHECK(db >= 0 && glGetError() == GL_NO_ERROR);
        glBindFramebuffer(GL_FRAMEBUFFER, was);
    }
    CHECK(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_INCOMPLETE_MISSING_ATTACHMENT);
    CHECK_ERR(full_tri(), GL_INVALID_FRAMEBUFFER_OPERATION);
    glFramebufferParameteri(GL_FRAMEBUFFER, GL_FRAMEBUFFER_DEFAULT_HEIGHT, 30);
    CHECK(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE && glCheckNamedFramebufferStatus(fb, GL_READ_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    // The size, the viewport and the scissor limit draws
    const GLuint flat = program(kFullVs, "#version 150\nvoid main() {}", nullptr);
    const GLuint coord = program(kFullVs, "#version 150\nuniform vec4 b; void main() { vec2 p = gl_FragCoord.xy; if (p.x < b.x || p.y < b.y || p.x > b.z || p.y > b.w) discard; }", nullptr);
    const GLuint upper = program(kFullVs, "#version 150\nlayout(origin_upper_left) in vec4 gl_FragCoord; uniform vec4 b; void main() { vec2 p = gl_FragCoord.xy; if (p.x < b.x || p.y < b.y || p.x > b.z || p.y > b.w) discard; }", nullptr);
    glUseProgram(flat), glViewport(0, 0, 200, 100), PASSED(40 * 30);
    glViewport(0, 0, 2, 3), PASSED(6);
    glViewport(38, 25, 100, 100), PASSED(2 * 5);
    glViewport(0, 0, 40, 30), glEnable(GL_SCISSOR_TEST), glScissor(1, 2, 3, 4), PASSED(12);
    glScissor(39, 28, 100, 100), PASSED(2), glDisable(GL_SCISSOR_TEST);
    for (const GLuint p : {coord, upper}) // window coordinates count from the edges of the framebuffer
        glUseProgram(p), glUniform4f(glGetUniformLocation(p, "b"), 0, 0, 5, 7), PASSED(35), glUniform4f(glGetUniformLocation(p, "b"), 38, 27, 100, 100), PASSED(6);
    glEnable(GL_SCISSOR_TEST), glScissor(0, 0, 40, 10), glUniform4f(glGetUniformLocation(upper, "b"), 0, 0, 40, 10), PASSED(0);
    glUniform4f(glGetUniformLocation(upper, "b"), 0, 20, 40, 30), PASSED(400), glDisable(GL_SCISSOR_TEST);
    glUseProgram(0), glMatrixMode(GL_PROJECTION), glLoadIdentity(), glMatrixMode(GL_MODELVIEW), glLoadIdentity(); // fixed function
    GLuint n = 0;
    if (!ctx().core) glBeginQuery(GL_SAMPLES_PASSED, q), glRectf(-1, -1, 1, 0), glEndQuery(GL_SAMPLES_PASSED), glGetQueryObjectuiv(q, GL_QUERY_RESULT, &n), EXPECT(n == 40 * 15);
    glUseProgram(flat);
    glFramebufferParameteri(GL_DRAW_FRAMEBUFFER, GL_FRAMEBUFFER_DEFAULT_WIDTH, 20), PASSED(20 * 30);
    glNamedFramebufferParameteri(fb, GL_FRAMEBUFFER_DEFAULT_HEIGHT, 10), PASSED(20 * 10);
    // Samples round up
    const GLuint count = program(kFullVs, "#version 150\n#extension GL_ARB_sample_shading : require\nuniform int n; void main() { if (gl_NumSamples != n) discard; }", nullptr);
    for (GLint s = 1; s <= lim[3]; ++s) {
        GLint real = 0, bufs = 0;
        glFramebufferParameteri(GL_FRAMEBUFFER, GL_FRAMEBUFFER_DEFAULT_SAMPLES, s), glGetIntegerv(GL_SAMPLES, &real), glGetIntegerv(GL_SAMPLE_BUFFERS, &bufs);
        glGetFramebufferParameteriv(GL_FRAMEBUFFER, GL_FRAMEBUFFER_DEFAULT_SAMPLES, &v);
        CHECK(real >= s && bufs == 1 && v == s);
        CHECK(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
        PASSED(200 * real);
        glEnable(GL_SAMPLE_MASK), glSampleMaski(0, 2), PASSED(200), glDisable(GL_SAMPLE_MASK), glSampleMaski(0, ~0u);
        glUseProgram(count), glUniform1i(glGetUniformLocation(count, "n"), real), PASSED(200 * real), glUseProgram(flat);
    }
    glFramebufferParameteri(GL_FRAMEBUFFER, GL_FRAMEBUFFER_DEFAULT_SAMPLES, 0), PASSED(200);
    // Layers of a geometry shader
    const GLuint layers = gs_program(kFullVs, "#version 150\nlayout(triangles) in; layout(triangle_strip, max_vertices = 12) out;\n"
                                     "void main() { for (int l = 0; l < 4; ++l) { for (int i = 0; i < 3; ++i) { gl_Position = gl_in[i].gl_Position; gl_Layer = l; EmitVertex(); } EndPrimitive(); } }",
                                     "#version 150\n#extension GL_ARB_fragment_layer_viewport : require\nvoid main() { if (gl_Layer != 2) discard; }");
    glFramebufferParameteri(GL_FRAMEBUFFER, GL_FRAMEBUFFER_DEFAULT_LAYERS, 4), glUseProgram(layers), PASSED(200);
    glUseProgram(flat);
    // Clears have no effect, reads no source
    CHECK_ERR(glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT), GL_NO_ERROR);
    uint8_t px[4];
    CHECK_ERR(glReadPixels(0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px), GL_INVALID_OPERATION);
    // Images replace the parameters, with a draw that does not reach them, too
    GLuint rb[2];
    glGenRenderbuffers(2, rb), glBindRenderbuffer(GL_RENDERBUFFER, rb[0]), glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8, 8, 6);
    glBindRenderbuffer(GL_RENDERBUFFER, rb[1]), glRenderbufferStorageMultisample(GL_RENDERBUFFER, 4, GL_RGBA8, 8, 6);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, rb[0]), PASSED(48);
    glUseProgram(coord), glUniform4f(glGetUniformLocation(coord, "b"), 0, 0, 5, 2), PASSED(10);
    glDrawBuffer(GL_NONE), PASSED(10), glUseProgram(flat), PASSED(48);
    glUseProgram(upper), glUniform4f(glGetUniformLocation(upper, "b"), 0, 0, 5, 2), PASSED(10), glUseProgram(flat);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, rb[1]), PASSED(192), glDrawBuffer(GL_COLOR_ATTACHMENT0), PASSED(192);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, 0), PASSED(200);
    glBindFramebuffer(GL_FRAMEBUFFER, 0), glViewport(0, 0, kW, kH), PASSED(kW * kH);
    glUseProgram(0), glBindVertexArray(0), glDeleteVertexArrays(1, &vao), glDeleteRenderbuffers(2, rb), glDeleteFramebuffers(1, &fb), glDeleteQueries(1, &q);
    for (const GLuint p : {flat, coord, upper, count, layers}) glDeleteProgram(p);
    CHECK(take_err() == GL_NO_ERROR);
}

void test_no_attachments() {
    no_attachments(); // top-down images
    HwScope hw;
    no_attachments();
    const uint32_t f2 = ctx().pipe_caps.features2;
    ctx().pipe_caps.features2 &= ~abi::kPipeFeat2EmptySamples, ctx().extensions.release();
    GLuint fb;
    GLint v = 0;
    CHECK(!listed_ext("GL_ARB_framebuffer_no_attachments"));
    glGenFramebuffers(1, &fb), glBindFramebuffer(GL_FRAMEBUFFER, fb);
    CHECK_ERR(glFramebufferParameteri(GL_FRAMEBUFFER, GL_FRAMEBUFFER_DEFAULT_WIDTH, 4), GL_INVALID_OPERATION);
    CHECK_ERR(glGetIntegerv(GL_MAX_FRAMEBUFFER_WIDTH, &v), GL_INVALID_ENUM);
    CHECK(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_INCOMPLETE_MISSING_ATTACHMENT);
    glBindFramebuffer(GL_FRAMEBUFFER, 0), glDeleteFramebuffers(1, &fb);
    ctx().pipe_caps.features2 = f2, ctx().extensions.release();
}
