// GL 4.1 to 4.6 parts: conditional rendering, mappings and context flags
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

void test_map_alignment() {
    GLint al = 0;
    CHECK_ERR(glGetIntegerv(GL_MIN_MAP_BUFFER_ALIGNMENT, &al), GL_NO_ERROR);
    CHECK(al >= 64);
    GLuint b[8];
    glGenBuffers(8, b);
    const uint8_t seed[3] = {7, 8, 9};
    for (uint32_t i = 0; i < 8; ++i) {
        const GLsizeiptr n = 1 + 77 * i * i;
        glBindBuffer(GL_ARRAY_BUFFER, b[i]);
        if (i & 1) glBufferData(GL_ARRAY_BUFFER, n, nullptr, GL_STATIC_DRAW);
        else glBufferStorage(GL_ARRAY_BUFFER, n, nullptr, GL_MAP_READ_BIT | GL_MAP_WRITE_BIT);
        auto* p = static_cast<uint8_t*>(glMapBuffer(GL_ARRAY_BUFFER, GL_READ_WRITE));
        CHECK(p && reinterpret_cast<uintptr_t>(p) % static_cast<uintptr_t>(al) == 0);
        for (GLsizeiptr k = 0; k < n; ++k) p[k] = static_cast<uint8_t>(k * 3 + i);
        CHECK(glUnmapBuffer(GL_ARRAY_BUFFER) == GL_TRUE);
        const GLintptr off = n / 2;
        p = static_cast<uint8_t*>(glMapBufferRange(GL_ARRAY_BUFFER, off, n - off, GL_MAP_READ_BIT));
        CHECK(p && reinterpret_cast<uintptr_t>(p - off) % static_cast<uintptr_t>(al) == 0 && *p == static_cast<uint8_t>(off * 3 + i));
        glUnmapBuffer(GL_ARRAY_BUFFER);
        if (i & 1) { // a new store of another size
            glBufferData(GL_ARRAY_BUFFER, n + 5000, nullptr, GL_STATIC_DRAW), glBufferSubData(GL_ARRAY_BUFFER, n, 3, seed);
            p = static_cast<uint8_t*>(glMapBufferRange(GL_ARRAY_BUFFER, n, 3, GL_MAP_READ_BIT));
            CHECK(p && reinterpret_cast<uintptr_t>(p - n) % static_cast<uintptr_t>(al) == 0 && p[2] == 9);
            glUnmapBuffer(GL_ARRAY_BUFFER);
        }
    }
    glBindBuffer(GL_ARRAY_BUFFER, b[1]), glBufferData(GL_ARRAY_BUFFER, 0, nullptr, GL_STATIC_DRAW);
    glBindBuffer(GL_ARRAY_BUFFER, 0), glDeleteBuffers(8, b);
    CHECK(take_err() == GL_NO_ERROR);
}

void test_cond_inverted() {
    GLuint q[2];
    glGenQueries(2, q);
    glBeginQuery(GL_SAMPLES_PASSED, q[0]), glEndQuery(GL_SAMPLES_PASSED);
    glBeginQuery(GL_SAMPLES_PASSED, q[1]), glRectf(-1, -1, 1, 1), glEndQuery(GL_SAMPLES_PASSED);
    CHECK(query_result(q[0]) == 0u && query_result(q[1]) != 0u);
    glClearColor(0, 0, 1, 1);
    for (GLenum m = GL_QUERY_WAIT; m <= GL_QUERY_BY_REGION_NO_WAIT_INVERTED; ++m)
        for (uint32_t i = 0; i < 2; ++i) {
            clear(0, 1, 0, 1), glClearColor(0, 0, 1, 1);
            CHECK_ERR(glBeginConditionalRender(q[i], m), GL_NO_ERROR);
            glClear(GL_COLOR_BUFFER_BIT), glEndConditionalRender();
            CHECK_PX(4, 4, (i != 0) != (m >= GL_QUERY_WAIT_INVERTED) ? 0xff0000ffu : 0xff00ff00u);
        }
    CHECK_ERR(glBeginConditionalRender(q[0], GL_QUERY_BY_REGION_NO_WAIT_INVERTED + 1), GL_INVALID_ENUM);
    glDeleteQueries(2, q), glClearColor(0, 0, 0, 0);
}

void test_context_flags() {
    GLint v = -1;
    CHECK_ERR(glGetIntegerv(GL_CONTEXT_RELEASE_BEHAVIOR, &v), GL_NO_ERROR);
    CHECK(v == GL_CONTEXT_RELEASE_BEHAVIOR_FLUSH);
    CHECK_ERR(glGetIntegerv(GL_CONTEXT_FLAGS, &v), GL_NO_ERROR);
    CHECK(!(v & GL_CONTEXT_FLAG_NO_ERROR_BIT));
    ctx().no_error = true;
    glGetIntegerv(GL_CONTEXT_FLAGS, &v);
    CHECK(v & GL_CONTEXT_FLAG_NO_ERROR_BIT);
    glEnable(0xffffu);
    CHECK(glGetError() == GL_NO_ERROR);
    glEnable(0xffffu), set_err(GL_OUT_OF_MEMORY, "test"), glEnable(0xffffu);
    CHECK(glGetError() == GL_OUT_OF_MEMORY && glGetError() == GL_NO_ERROR);
    ctx().no_error = false;
    CHECK_ERR(glEnable(0xffffu), GL_INVALID_ENUM);
    const char* ext = reinterpret_cast<const char*>(glGetString(GL_EXTENSIONS));
    const bool sw = ctx().pipe_caps.features2 & abi::kPipeFeat2ShaderPrecision;
    CHECK(std::strstr(ext, "GL_KHR_no_error") && std::strstr(ext, "GL_KHR_context_flush_control") && std::strstr(ext, "GL_ARB_map_buffer_alignment"));
    CHECK((std::strstr(ext, "GL_ARB_shader_precision") != nullptr) == sw);
    glGetIntegerv(GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS, &v);
    CHECK(!compute_ok() || !tess_ok() || v >= 96);
    for (GLint u : {0, 79, v - 1}) {
        CHECK_ERR(glActiveTexture(GL_TEXTURE0 + static_cast<GLenum>(u)), GL_NO_ERROR);
        GLint a = 0;
        glGetIntegerv(GL_ACTIVE_TEXTURE, &a);
        CHECK(u >= v || a == static_cast<GLint>(GL_TEXTURE0) + u);
    }
    CHECK_ERR(glActiveTexture(GL_TEXTURE0 + static_cast<GLenum>(v)), GL_INVALID_ENUM);
    glActiveTexture(GL_TEXTURE0);
}

#define V46(ext) "#version 150\n#extension " ext " : require\n"
constexpr const char* kRectVs = "#version 130\nvoid main() { gl_Position = gl_Vertex; }";

void test_derivative_control() {
    HwScope hw;
    CHECK(listed_ext("GL_ARB_derivative_control") == !!(ctx().pipe_caps.features2 & abi::kPipeFeat2FineDerivatives));
    if (!listed_ext("GL_ARB_derivative_control")) return;
    const GLuint p = program(kRectVs, V46("GL_ARB_derivative_control") "out vec4 o; void main() { float a = floor(gl_FragCoord.x) * floor(gl_FragCoord.y);\n"
                                      "    o = vec4(dFdxFine(a), dFdyFine(a), dFdxCoarse(a), fwidthFine(a)); }");
    FloatTarget rt(8, 8);
    glUseProgram(p), glRectf(-1, -1, 1, 1), rt.read();
    int bad = 0;
    for (int y = 0; y < 8; ++y)
        for (int x = 0; x < 8; ++x) {
            const float* o = rt.at(x, y); // within the row and the column of the pixel
            bad += o[0] != float(y) || o[1] != float(x) || (o[2] != float(y & ~1) && o[2] != float(y | 1)) || o[3] != float(x + y);
        }
    CHECK(bad == 0);
    glUseProgram(0), glDeleteProgram(p);
    CHECK(take_err() == GL_NO_ERROR);
}

void test_texture_samples() {
    HwScope hw;
    CHECK(listed_ext("GL_ARB_shader_texture_image_samples") == listed_ext("GL_ARB_texture_multisample"));
    if (!listed_ext("GL_ARB_shader_texture_image_samples")) return;
    GLuint t[3];
    glGenTextures(3, t);
    GLint max = 0;
    glGetIntegerv(GL_MAX_COLOR_TEXTURE_SAMPLES, &max);
    glBindTexture(GL_TEXTURE_2D_MULTISAMPLE, t[0]), glTexImage2DMultisample(GL_TEXTURE_2D_MULTISAMPLE, 4, GL_RGBA8, 4, 4, GL_TRUE);
    glBindTexture(GL_TEXTURE_2D_MULTISAMPLE, t[1]), glTexImage2DMultisample(GL_TEXTURE_2D_MULTISAMPLE, max, GL_RGBA8, 4, 4, GL_TRUE);
    glBindTexture(GL_TEXTURE_2D, t[2]), glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    GLint n[2] = {};
    for (int i = 0; i < 2; ++i) glBindTexture(GL_TEXTURE_2D_MULTISAMPLE, t[i]), glGetTexLevelParameteriv(GL_TEXTURE_2D_MULTISAMPLE, 0, GL_TEXTURE_SAMPLES, &n[i]);
    const GLuint p = program(kPointVs, V46("GL_ARB_shader_texture_image_samples") "uniform sampler2D x; uniform sampler2DMS s[6]; out vec4 o;\n"
                                       "void main() { o = vec4(textureSamples(s[0]), textureSamples(s[5]), textureSamples(s[2]), texture(x, vec2(0)).x); }", "p");
    glUseProgram(p);
    GLint units[6] = {1, 1, 2, 1, 1, 2};
    glUniform1i(glGetUniformLocation(p, "x"), 0), glUniform1iv(glGetUniformLocation(p, "s"), 6, units);
    FloatTarget rt(1, 1);
    glActiveTexture(GL_TEXTURE0), glBindTexture(GL_TEXTURE_2D, t[2]);
    glActiveTexture(GL_TEXTURE1), glBindTexture(GL_TEXTURE_2D_MULTISAMPLE, t[0]), glActiveTexture(GL_TEXTURE2), glBindTexture(GL_TEXTURE_2D_MULTISAMPLE, t[1]);
    draw_point(), rt.read();
    const float* o = rt.at(0, 0);
    CHECK(o[0] == float(n[0]) && o[1] == float(n[1]) && o[2] == float(n[1]) && n[0] >= 4);
    // Other textures without another program, then other units
    glBindTexture(GL_TEXTURE_2D_MULTISAMPLE, t[0]), glActiveTexture(GL_TEXTURE1), glBindTexture(GL_TEXTURE_2D_MULTISAMPLE, t[1]), draw_point(), rt.read();
    CHECK(o[0] == float(n[1]) && o[1] == float(n[0]) && o[2] == float(n[0]));
    units[5] = 1, glUniform1iv(glGetUniformLocation(p, "s"), 6, units), draw_point(), rt.read();
    CHECK(o[0] == float(n[1]) && o[1] == float(n[1]) && o[2] == float(n[0]));
    glBindTexture(GL_TEXTURE_2D_MULTISAMPLE, 0), glActiveTexture(GL_TEXTURE2), glBindTexture(GL_TEXTURE_2D_MULTISAMPLE, 0), glActiveTexture(GL_TEXTURE0), glBindTexture(GL_TEXTURE_2D, 0);
    glUseProgram(0), glDeleteProgram(p), glDeleteTextures(3, t);
    CHECK(take_err() == GL_NO_ERROR);
}

void test_group_vote() {
    HwScope hw;
    CHECK(listed_ext("GL_ARB_shader_group_vote") == listed_ext("GL_EXT_gpu_shader4"));
    if (!listed_ext("GL_ARB_shader_group_vote")) return;
    const GLuint p = program(kRectVs, V46("GL_ARB_shader_group_vote") "uniform bool all; out vec4 o; void main() {\n"
        "    if (gl_FragCoord.x < 3.0) discard;\n    ivec2 c = ivec2(gl_FragCoord.xy); bool b = all || ((c.x ^ c.y) & 1) == 0;\n"
        "    o = vec4(anyInvocationARB(b), allInvocationsARB(b), allInvocationsEqualARB(b), anyInvocationARB(gl_FragCoord.x < 3.0)); }");
    FloatTarget rt(16, 16);
    glUseProgram(p);
    for (int all = 0; all < 2; ++all) {
        glUniform1i(glGetUniformLocation(p, "all"), all), glClear(GL_COLOR_BUFFER_BIT), glRectf(-1, -1, 1, 1), rt.read();
        int bad = 0;
        for (int y = 0; y < 16; ++y)
            for (int x = 3; x < 16; ++x) { // the groups are up to the implementation, the relations are not
                const float* o = rt.at(x, y);
                const bool b = all || !((x ^ y) & 1);
                bad += (b && o[0] != 1) || (!b && o[1] != 0) || o[3] != 0 || (all && (o[1] != 1 || o[2] != 1)) || (o[1] == 1 && o[2] != 1) || (o[0] == 0 && o[2] != 1) ||
                       (o[2] == 1 && o[0] != o[1]) || (o[2] == 0 && (o[0] != 1 || o[1] != 0));
            }
        CHECK(bad == 0);
    }
    glUseProgram(0), glDeleteProgram(p);
    if (listed_ext("GL_ARB_compute_shader")) {
        const GLuint c = compute_program("#version 330\n#extension GL_ARB_compute_shader : require\n#extension GL_ARB_shader_storage_buffer_object : require\n#extension GL_ARB_shader_group_vote : require\n"
            "layout(local_size_x = 8) in; layout(std430) buffer B { uint v[]; }; void main() { uint i = gl_LocalInvocationID.x; bool b = i == 3u;\n"
            "    v[i] = uint(anyInvocationARB(b)) | uint(allInvocationsARB(b)) << 1 | uint(allInvocationsEqualARB(b)) << 2 | uint(allInvocationsARB(i < 8u)) << 3; }");
        DataBuffer b(GL_SHADER_STORAGE_BUFFER, std::vector<uint32_t>(8, 99));
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, b.id), glUseProgram(c), glDispatchCompute(1, 1, 1), glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT);
        const std::vector<uint32_t> v = b.get();
        for (uint32_t i = 0; i < 8; ++i) CHECK((v[i] & 8) && (i == 3 ? (v[i] & 1) != 0 : !(v[i] & 2)) && (((v[i] & 1) == (v[i] >> 1 & 1)) == !!(v[i] & 4)));
        if (ctx().pipe_caps.features2 & abi::kPipeFeat2GroupVote) CHECK(v[2] == 9 || v[2] == 12);
        glUseProgram(0), glDeleteProgram(c);
    }
    CHECK(take_err() == GL_NO_ERROR);
}

void test_texture_barrier() {
    HwScope hw;
    CHECK(listed_ext("GL_ARB_texture_barrier") == !!(ctx().pipe_caps.features2 & abi::kPipeFeat2TargetReads));
    CHECK(listed_ext("GL_ARB_texture_barrier") == listed_ext("GL_NV_texture_barrier"));
    if (!listed_ext("GL_ARB_texture_barrier") || !listed_ext("GL_EXT_gpu_shader4")) return;
    const GLuint p = program("#version 130\nvoid main() { gl_Position = gl_Vertex; }", "#version 130\nuniform sampler2D t; out vec4 o; void main() { o = texelFetch(t, ivec2(gl_FragCoord.xy), 0) * 2.0 + 1.0; }");
    FloatTarget rt(8, 8);
    glClear(GL_COLOR_BUFFER_BIT), glUseProgram(p), glBindTexture(GL_TEXTURE_2D, rt.tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST), glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    for (int i = 0; i < 6; ++i) { // immediate geometry of the same state must not become one draw
        glBegin(GL_QUADS), glVertex2f(-1, -1), glVertex2f(1, -1), glVertex2f(1, 1), glVertex2f(-1, 1), glEnd();
        if (i & 1) glTextureBarrier();
        else glTextureBarrierNV();
    }
    glBindTexture(GL_TEXTURE_2D, 0), rt.read();
    CHECK(rt.at(0, 0)[0] == 63 && rt.at(7, 7)[3] == 63 && rt.at(3, 5)[1] == 63);
    // Two targets, the second is the one sampled
    GLuint t2;
    glGenTextures(1, &t2), glBindTexture(GL_TEXTURE_2D, t2), glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, 8, 8, 0, GL_RGBA, GL_FLOAT, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST), glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D, t2, 0);
    const GLenum both[2] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1};
    glDrawBuffers(2, both), glClear(GL_COLOR_BUFFER_BIT);
    const GLuint p2 = program("#version 130\nvoid main() { gl_Position = gl_Vertex; }", "#version 130\nuniform sampler2D t; void main() { vec4 v = texelFetch(t, ivec2(gl_FragCoord.xy), 0); gl_FragData[0] = v; gl_FragData[1] = v + 1.0; }");
    glUseProgram(p2);
    for (int i = 0; i < 5; ++i) glRectf(-1, -1, 1, 1), glTextureBarrier();
    glBindTexture(GL_TEXTURE_2D, 0), rt.read();
    CHECK(rt.at(0, 0)[0] == 4 && rt.at(6, 2)[2] == 4);
    glDrawBuffers(1, both), glUseProgram(0), glDeleteTextures(1, &t2), glDeleteProgram(p), glDeleteProgram(p2);
    CHECK(take_err() == GL_NO_ERROR);
}

void test_indirect_count() {
    HwScope hw;
    CHECK(listed_ext("GL_ARB_indirect_parameters") == listed_ext("GL_ARB_multi_draw_indirect"));
    if (!listed_ext("GL_ARB_indirect_parameters")) return;
    const GLuint p = program(kPointVs, V15 "out vec4 o; void main() { o = vec4(1); }", "p");
    const uint32_t cmds[] = {1, 1, 0, 0, 1, 1, 1, 0, 1, 1, 2, 0}, ecmds[] = {1, 1, 0, 0, 0, 1, 1, 1, 0, 0, 1, 1, 2, 0, 0}, counts[] = {77, 2, 9, 0, uint32_t(-1)};
    const uint16_t idx[] = {2, 1, 0};
    const float pos[] = {-0.75f, -0.25f, 0.25f};
    GLuint b[5];
    GLint v = 0;
    glGenBuffers(5, b), glBindBuffer(GL_DRAW_INDIRECT_BUFFER, b[0]), glBufferData(GL_DRAW_INDIRECT_BUFFER, sizeof(cmds), cmds, GL_STATIC_DRAW);
    CHECK_ERR(glMultiDrawArraysIndirectCountARB(GL_POINTS, nullptr, 4, 3, 0), GL_INVALID_OPERATION); // no parameter buffer
    glBindBuffer(GL_PARAMETER_BUFFER_ARB, b[1]), glBufferData(GL_PARAMETER_BUFFER_ARB, sizeof(counts), counts, GL_STATIC_DRAW);
    glGetIntegerv(GL_PARAMETER_BUFFER_BINDING_ARB, &v); CHECK(GLuint(v) == b[1]);
    glBindBuffer(GL_ARRAY_BUFFER, b[2]), glBufferData(GL_ARRAY_BUFFER, sizeof(pos), pos, GL_STATIC_DRAW);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, b[3]), glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(idx), idx, GL_STATIC_DRAW);
    glBindBuffer(GL_COPY_READ_BUFFER, b[4]), glBufferData(GL_COPY_READ_BUFFER, sizeof(ecmds), ecmds, GL_STATIC_DRAW);
    glVertexAttribPointer(0, 1, GL_FLOAT, GL_FALSE, 0, nullptr), glEnableVertexAttribArray(0);
    FloatTarget rt(4, 1);
    glUseProgram(p);
    auto drawn = [&] {
        uint32_t m = 0;
        rt.read();
        for (int x = 0; x < 4; ++x) m |= (rt.at(x, 0)[0] == 1.0f) << x;
        return glClear(GL_COLOR_BUFFER_BIT), m;
    };
    glClear(GL_COLOR_BUFFER_BIT);
    const struct { GLintptr at; GLsizei max; uint32_t want; } t[] = {{4, 3, 3}, {4, 1, 1}, {8, 3, 7}, {8, 0, 0}, {12, 3, 0}};
    for (const auto& e : t) {
        glBindBuffer(GL_DRAW_INDIRECT_BUFFER, b[0]);
        CHECK_ERR(glMultiDrawArraysIndirectCountARB(GL_POINTS, nullptr, e.at, e.max, 0), GL_NO_ERROR); CHECK(drawn() == e.want);
        glBindBuffer(GL_DRAW_INDIRECT_BUFFER, b[4]);
        CHECK_ERR(glMultiDrawElementsIndirectCountARB(GL_POINTS, GL_UNSIGNED_SHORT, nullptr, e.at, e.max, 20), GL_NO_ERROR);
        const uint32_t w = e.want;
        CHECK(drawn() == ((w & 1) << 2 | (w & 2) | w >> 2));
    }
    CHECK_ERR(glMultiDrawArraysIndirectCountARB(GL_POINTS, nullptr, 2, 3, 0), GL_INVALID_VALUE);
    CHECK_ERR(glMultiDrawArraysIndirectCountARB(GL_POINTS, nullptr, 4, -1, 0), GL_INVALID_VALUE);
    CHECK_ERR(glMultiDrawArraysIndirectCountARB(GL_POINTS, nullptr, 20, 3, 0), GL_INVALID_OPERATION); // behind the end
    CHECK_ERR(glMultiDrawElementsIndirectCountARB(GL_POINTS, GL_FLOAT, nullptr, 4, 3, 0), GL_INVALID_ENUM);
    glDisableVertexAttribArray(0), glUseProgram(0), glDeleteProgram(p), glDeleteBuffers(5, b);
    glGetIntegerv(GL_PARAMETER_BUFFER_BINDING_ARB, &v); CHECK(v == 0 && take_err() == GL_NO_ERROR);
}

void test_overflow_queries() {
    HwScope hw;
    CHECK(listed_ext("GL_ARB_transform_feedback_overflow_query") == listed_ext("GL_ARB_transform_feedback3"));
    if (!listed_ext("GL_ARB_transform_feedback_overflow_query")) return;
    GLuint q[8];
    GLint v = 0;
    glGenQueries(8, q);
    const GLenum any = GL_TRANSFORM_FEEDBACK_OVERFLOW_ARB, one = GL_TRANSFORM_FEEDBACK_STREAM_OVERFLOW_ARB;
    // The vertex shader's output, with room for three points
    const GLuint p = glCreateProgram();
    const char* name = "a";
    glAttachShader(p, shader(GL_VERTEX_SHADER, V15 "out float a; void main() { a = float(gl_VertexID); gl_Position = vec4(0, 0, 0, 1); }"));
    glAttachShader(p, shader(GL_FRAGMENT_SHADER, V15 "out vec4 o; void main() { o = vec4(1); }"));
    glTransformFeedbackVaryings(p, 1, &name, GL_INTERLEAVED_ATTRIBS), glLinkProgram(p), glUseProgram(p);
    GLuint b = gs5_buffer(0, 12);
    auto run = [&](GLsizei n, GLsizei paused) {
        glBeginQuery(any, q[0]), glBeginQueryIndexed(one, 0, q[1]);
        glBeginTransformFeedback(GL_POINTS), glDrawArrays(GL_POINTS, 0, n), glPauseTransformFeedback();
        glDrawArrays(GL_POINTS, 0, paused), glResumeTransformFeedback(), glEndTransformFeedback();
        glDrawArrays(GL_POINTS, 0, paused), glEndQuery(any), glEndQueryIndexed(one, 0);
        CHECK(gs5_result(q[0]) == gs5_result(q[1]));
        return gs5_result(q[0]);
    };
    CHECK(run(3, 7) == 0 && run(4, 1) == 1 && run(2, 7) == 0 && run(9, 0) == 1 && take_err() == GL_NO_ERROR);
    // Conditional rendering: drawn when there was an overflow
    glUseProgram(0);
    for (const int over : {0, 1}) {
        glUseProgram(p), run(over ? 5 : 1, 0), glUseProgram(0);
        for (GLenum m : {GL_QUERY_WAIT, GL_QUERY_WAIT_INVERTED}) {
            clear(0, 1, 0, 1), glClearColor(0, 0, 1, 1);
            CHECK_ERR(glBeginConditionalRender(q[over], m), GL_NO_ERROR);
            glClear(GL_COLOR_BUFFER_BIT), glEndConditionalRender();
            CHECK_PX(4, 4, (over != 0) == (m == GL_QUERY_WAIT) ? 0xff0000ffu : 0xff00ff00u);
        }
    }
    glClearColor(0, 0, 0, 0);
    CHECK_ERR(glBeginQueryIndexed(any, 1, q[0]), GL_INVALID_VALUE);
    glGetIntegerv(GL_MAX_VERTEX_STREAMS, &v);
    CHECK_ERR(glBeginQueryIndexed(one, GLuint(v), q[1]), GL_INVALID_VALUE);
    glGetQueryiv(any, GL_QUERY_COUNTER_BITS, &v); CHECK(v == 1);
    glBeginQuery(any, q[0]), glGetQueryiv(any, GL_CURRENT_QUERY, &v); CHECK(GLuint(v) == q[0]);
    CHECK_ERR(glBeginQuery(any, q[2]), GL_INVALID_OPERATION);
    glEndQuery(any);
    CHECK_ERR(glBeginQuery(one, q[0]), GL_INVALID_OPERATION); // a query of another type
    glDeleteProgram(p), glDeleteBuffers(1, &b);
    glGetIntegerv(GL_MAX_VERTEX_STREAMS, &v);
    if (v < 4) return glDeleteQueries(8, q);

    glDeleteQueries(8, q), glGenQueries(8, q);
    // Streams 0, 1 and 3 have buffers, the one of stream 1 is too small
    const GLuint g = glCreateProgram();
    glAttachShader(g, shader(GL_VERTEX_SHADER, V15 "void main() { gl_Position = vec4(0, 0, 0, 1); }"));
    glAttachShader(g, shader(GL_GEOMETRY_SHADER, G5 "layout(points) in; layout(points, max_vertices = 8) out; layout(stream = 0) out float a; layout(stream = 1) out float b; layout(stream = 3) out float d;\n"
        "void main() { a = 1.0; gl_Position = gl_in[0].gl_Position; EmitVertex(); EndPrimitive(); for (int i = 0; i < 2; ++i) { b = 2.0; EmitStreamVertex(1); EndStreamPrimitive(1); }\n"
        " d = 3.0; EmitStreamVertex(3); EndStreamPrimitive(3); EmitStreamVertex(2); EndStreamPrimitive(2); }"));
    glAttachShader(g, shader(GL_FRAGMENT_SHADER, V15 "out vec4 o; void main() { o = vec4(1); }"));
    const char* names[] = {"a", "gl_NextBuffer", "b", "gl_NextBuffer", "d"};
    glTransformFeedbackVaryings(g, 5, names, GL_INTERLEAVED_ATTRIBS), glLinkProgram(g), glUseProgram(g);
    CHECK(prog_int(g, GL_LINK_STATUS) == 1);
    GLuint buf[3] = {gs5_buffer(0, 64), gs5_buffer(1, 20), gs5_buffer(2, 64)};
    for (const bool counted : {false, true}) // also beside queries of the same counts
        for (const GLsizei n : {2, 3}) {
            for (GLuint s = 0; s < 4; ++s) glBeginQueryIndexed(one, s, q[s]);
            glBeginQuery(any, q[4]);
            if (counted) glBeginQueryIndexed(GL_PRIMITIVES_GENERATED, 1, q[5]), glBeginQueryIndexed(GL_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN, 1, q[6]);
            glDrawArrays(GL_POINTS, 0, 20), glBeginTransformFeedback(GL_POINTS), glDrawArrays(GL_POINTS, 0, n - 1), glDrawArrays(GL_POINTS, 0, 1);
            glPauseTransformFeedback(), glDrawArrays(GL_POINTS, 0, 9), glResumeTransformFeedback(), glEndTransformFeedback();
            for (GLuint s = 0; s < 4; ++s) glEndQueryIndexed(one, s);
            glEndQuery(any);
            if (counted) {
                glEndQueryIndexed(GL_PRIMITIVES_GENERATED, 1), glEndQueryIndexed(GL_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN, 1);
                CHECK(gs5_result(q[5]) == 2u * GLuint(20 + n + 9) && gs5_result(q[6]) == GLuint(n == 3 ? 5 : 4));
            }
            const GLuint full = n == 3;
            CHECK(gs5_result(q[0]) == 0 && gs5_result(q[1]) == full && gs5_result(q[2]) == 0 && gs5_result(q[3]) == 0 && gs5_result(q[4]) == full);
        }
    // A query begun while recording counts from there on
    glBeginTransformFeedback(GL_POINTS), glDrawArrays(GL_POINTS, 0, 1), glBeginQuery(GL_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN, q[7]);
    glDrawArrays(GL_POINTS, 0, 2), glEndQuery(GL_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN), glEndTransformFeedback();
    CHECK(gs5_result(q[7]) == 2);
    glUseProgram(0), glDeleteProgram(g), glDeleteQueries(8, q), glDeleteBuffers(3, buf);
    CHECK(take_err() == GL_NO_ERROR);
}

// --- ETC2 and EAC (GL_ARB_ES3_compatibility) ---
void test_etc2() {
    const uint32_t caps = ctx().caps;
    ctx().caps |= abi::kDrmCapPipeHw; state_changed(kSgAll);
    GLuint vao, fb, out;
    glGenVertexArrays(1, &vao), glBindVertexArray(vao);
    glGenTextures(1, &out), glBindTexture(GL_TEXTURE_2D, out), glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA32F, 16, 16);
    glGenFramebuffers(1, &fb), glBindFramebuffer(GL_FRAMEBUFFER, fb), glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, out, 0);
    glViewport(0, 0, 16, 16);
    const char* vs = "#version 150\nvoid main() { gl_Position = vec4(gl_VertexID == 1 ? 3 : -1, gl_VertexID == 2 ? 3 : -1, 0.5, 1); }";
    const GLuint flat = program(vs, "#version 130\nuniform sampler2D t; out vec4 o; void main() { o = texelFetch(t, ivec2(gl_FragCoord.xy), 0); }");
    const GLuint arr = program(vs, "#version 130\n#extension GL_EXT_texture_array : require\nuniform sampler2DArray t; out vec4 o; void main() { o = texelFetch(t, ivec3(gl_FragCoord.xy, 1), 0); }");
    uint32_t seed = 12345;
    for (GLenum f = GL_COMPRESSED_R11_EAC; f <= GL_COMPRESSED_SRGB8_ALPHA8_ETC2_EAC; ++f) {
        const abi::PipeFmt pf = comp_fmt(static_cast<GLint>(f));
        CHECK(pf != abi::PipeFmt::kNone);
        const uint32_t bb = gpu::bc::block_bytes(pf);
        const bool eac = f <= GL_COMPRESSED_SIGNED_RG11_EAC, sgn = f == GL_COMPRESSED_SIGNED_R11_EAC || f == GL_COMPRESSED_SIGNED_RG11_EAC;
        const bool two = f == GL_COMPRESSED_RG11_EAC || f == GL_COMPRESSED_SIGNED_RG11_EAC, srgb = raw_fmt(pf) != pf;
        static uint8_t blk[2][256], back[512];
        static GLfloat want[2][16][16][4], lin[2][16][16][4], px[16][16][4];
        for (auto& l : blk) for (uint8_t& b : l) seed = seed * 1103515245u + 12345u, b = static_cast<uint8_t>(seed >> 16);
        for (uint32_t l = 0; l < 2; ++l)
            for (uint32_t b = 0; b < 16; ++b) {
                const uint8_t* src = blk[l] + b * bb;
                uint8_t c[64] = {};
                if (!eac) gpu::bc::decode(gpu::bc::linear_fmt(pf), src, c);
                for (uint32_t i = 0; i < 16; ++i)
                    for (uint32_t k = 0; k < 4; ++k) {
                        float v = eac && k < (two ? 2u : 1u) ? float(gpu::etc2::eac_texel(sgn ? gpu::etc2::Eac::kR11Signed : gpu::etc2::Eac::kR11, src + 8 * k, i)) / (sgn ? 1023.0f : 2047.0f)
                                  : eac ? float(k == 3) : float(c[4 * i + k]) / 255.0f;
                        want[l][b / 4 * 4 + i / 4][b % 4 * 4 + i % 4][k] = v;
                        if (srgb && k < 3) v = v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f);
                        lin[l][b / 4 * 4 + i / 4][b % 4 * 4 + i % 4][k] = v;
                    }
            }
        auto near = [&](const GLfloat* a, const GLfloat* b) {
            float worst = 0;
            for (int i = 0; i < 1024; ++i) worst = std::fmax(worst, std::fabs(a[i] - b[i]));
            if (worst > 0.0005f) std::printf("  format 0x%x: error %g\n", f, worst);
            return worst <= 0.0005f;
        };
        GLuint t[4];
        GLint v = 0;
        glGenTextures(4, t), glBindTexture(GL_TEXTURE_2D, t[0]);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST), glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        CHECK_ERR(glCompressedTexImage2D(GL_TEXTURE_2D, 0, f, 16, 16, 0, GLsizei(16 * bb), blk[0]), GL_NO_ERROR);
        glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_INTERNAL_FORMAT, &v); CHECK(v == GLint(f));
        glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_COMPRESSED_IMAGE_SIZE, &v); CHECK(v == GLint(16 * bb));
        glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_RED_TYPE, &v); CHECK(v == (sgn ? GL_SIGNED_NORMALIZED : GL_UNSIGNED_NORMALIZED));
        glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_RED_SIZE, &v); CHECK(v == (eac ? 11 : 8));
        glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_GREEN_SIZE, &v); CHECK(v == (two ? 11 : eac ? 0 : 8));
        glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_FLOAT, px); CHECK(near(px[0][0], want[0][0][0]));
        glGetCompressedTexImage(GL_TEXTURE_2D, 0, back); CHECK(!std::memcmp(back, blk[0], 16 * bb));
        glUseProgram(flat), glDrawArrays(GL_TRIANGLES, 0, 3), glReadPixels(0, 0, 16, 16, GL_RGBA, GL_FLOAT, px); CHECK(near(px[0][0], lin[0][0][0]));
        // Arrays in immutable storage, views of the format itself, mipmaps
        glBindTexture(GL_TEXTURE_2D_ARRAY, t[1]);
        CHECK_ERR(glTexStorage3D(GL_TEXTURE_2D_ARRAY, 1, f, 16, 16, 2), GL_NO_ERROR);
        for (GLint l = 0; l < 2; ++l) CHECK_ERR(glCompressedTexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, 0, 0, l, 16, 16, 1, f, GLsizei(16 * bb), blk[l]), GL_NO_ERROR);
        glUseProgram(arr), glDrawArrays(GL_TRIANGLES, 0, 3), glReadPixels(0, 0, 16, 16, GL_RGBA, GL_FLOAT, px); CHECK(near(px[0][0], lin[1][0][0]));
        if (listed_ext("GL_ARB_texture_view")) {
            CHECK_ERR(glTextureView(t[2], GL_TEXTURE_2D, t[1], GL_COMPRESSED_RGBA_S3TC_DXT5_EXT, 0, 1, 1, 1), GL_INVALID_OPERATION);
            CHECK_ERR(glTextureView(t[2], GL_TEXTURE_2D, t[1], f, 0, 1, 1, 1), GL_NO_ERROR);
            glBindTexture(GL_TEXTURE_2D, t[2]), glUseProgram(flat), glDrawArrays(GL_TRIANGLES, 0, 3), glReadPixels(0, 0, 16, 16, GL_RGBA, GL_FLOAT, px);
            CHECK(near(px[0][0], lin[1][0][0]));
        }
        uint8_t one[256]; // the same block everywhere is the same image in every level, where a level has whole blocks
        for (uint32_t i = 0; i < 16; ++i) std::memcpy(one + i * bb, blk[0], bb);
        glBindTexture(GL_TEXTURE_2D, t[0]), glCompressedTexImage2D(GL_TEXTURE_2D, 0, f, 16, 16, 0, GLsizei(16 * bb), one);
        CHECK_ERR(glGenerateMipmap(GL_TEXTURE_2D), GL_NO_ERROR);
        glGetTexLevelParameteriv(GL_TEXTURE_2D, 2, GL_TEXTURE_INTERNAL_FORMAT, &v); CHECK(v == GLint(f));
        GLfloat top[16][4], mip[4][4], avg = 0;
        glCompressedTexImage2D(GL_TEXTURE_2D, 0, f, 4, 4, 0, GLsizei(bb), one), glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_FLOAT, top);
        glGenerateMipmap(GL_TEXTURE_2D), glGetTexImage(GL_TEXTURE_2D, 2, GL_RGBA, GL_FLOAT, mip);
        for (auto& c : top) avg += c[0] / 16;
        if (f != GL_COMPRESSED_RGB8_PUNCHTHROUGH_ALPHA1_ETC2 && f != GL_COMPRESSED_SRGB8_PUNCHTHROUGH_ALPHA1_ETC2) CHECK(std::fabs(mip[0][0] - avg) < 0.06f);
        // Every face of a cube map
        glBindTexture(GL_TEXTURE_CUBE_MAP, t[3]);
        for (GLenum face = 0; face < 6; ++face) CHECK_ERR(glCompressedTexImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X + face, 0, f, 16, 16, 0, GLsizei(16 * bb), blk[face & 1]), GL_NO_ERROR);
        glGetTexImage(GL_TEXTURE_CUBE_MAP_NEGATIVE_Z, 0, GL_RGBA, GL_FLOAT, px); CHECK(near(px[0][0], want[1][0][0]));
        // No images of texels, no 3D images, no border
        glBindTexture(GL_TEXTURE_2D, t[0]);
        CHECK_ERR(glTexImage2D(GL_TEXTURE_2D, 0, GLint(f), 16, 16, 0, GL_RGBA, GL_FLOAT, nullptr), GL_INVALID_OPERATION);
        CHECK_ERR(glCopyTexImage2D(GL_TEXTURE_2D, 0, f, 0, 0, 8, 8, 0), GL_INVALID_OPERATION);
        CHECK_ERR(glTexImage3D(GL_TEXTURE_2D_ARRAY, 0, GLint(f), 16, 16, 2, 0, GL_RGBA, GL_FLOAT, nullptr), GL_INVALID_OPERATION);
        CHECK_ERR(glCompressedTexImage3D(GL_TEXTURE_3D, 0, f, 4, 4, 1, 0, GLsizei(bb), blk[0]), GL_INVALID_OPERATION);
        CHECK_ERR(glTexStorage3D(GL_TEXTURE_3D, 1, f, 4, 4, 1), GL_INVALID_OPERATION);
        CHECK_ERR(glCompressedTexImage2D(GL_TEXTURE_2D, 0, f, 16, 16, 0, GLsizei(16 * bb - 1), blk[0]), GL_INVALID_VALUE);
        CHECK_ERR(glCompressedTexSubImage2D(GL_TEXTURE_2D, 0, 2, 0, 4, 4, f, GLsizei(bb), blk[0]), GL_INVALID_VALUE); // of a 4x4 image
        glDeleteTextures(4, t);
        CHECK(take_err() == GL_NO_ERROR);
    }
    glUseProgram(0), glBindFramebuffer(GL_FRAMEBUFFER, 0), glBindVertexArray(0), glViewport(0, 0, kW, kH);
    glDeleteProgram(flat), glDeleteProgram(arr), glDeleteTextures(1, &out), glDeleteFramebuffers(1, &fb), glDeleteVertexArrays(1, &vao);
    CHECK(take_err() == GL_NO_ERROR);
    ctx().caps = caps; state_changed(kSgAll);
}

// --- GLSL ES 3.00 programs, the fixed restart index and the conservative query (GL_ARB_ES3_compatibility) ---
void test_es3() {
    CHECK(listed_ext("GL_ARB_ES3_compatibility") == gl33());
    if (!gl33()) return;
    GLint v = 0;
    GLint64 w = 0;
    CHECK_ERR(glGetInteger64v(GL_MAX_ELEMENT_INDEX, &w), GL_NO_ERROR); CHECK(w == 0xffffffffll);
    CHECK_ERR(glGetIntegerv(GL_PRIMITIVE_RESTART_FIXED_INDEX, &v), GL_NO_ERROR); CHECK(!v);
    GLuint vao, buf[2], ubo;
    glGenVertexArrays(1, &vao), glBindVertexArray(vao), glGenBuffers(2, buf), glGenBuffers(1, &ubo);
    const char* vs = "#version 300 es\nlayout(location = 2) in vec2 p; flat out int k; out mediump vec2 t; uniform int n; layout(std140) uniform B { vec4 s; } b;\n"
                     "void main() { gl_Position = vec4(p * b.s.xy, 0.5, 1.0); k = n + gl_VertexID * 0; t = p; }";
    const char* fs = "#version 300 es\nprecision mediump float; flat in highp int k; in vec2 t; out vec4 c; uniform sampler2D s;\n"
                     "void main() { c = k == 3 ? vec4(texture(s, t).rg, unpackSnorm2x16(packSnorm2x16(vec2(1.0, 0.0))).x, 1.0) : vec4(0.0); }";
    const GLuint pr = program(vs, fs);
    glUseProgram(pr), glUniform1i(glGetUniformLocation(pr, "n"), 3), glUniform1i(glGetUniformLocation(pr, "s"), 0), glUniformBlockBinding(pr, glGetUniformBlockIndex(pr, "B"), 1);
    CHECK(glGetAttribLocation(pr, "p") == 2);
    const GLfloat one[4] = {1, 1, 1, 1};
    glBindBuffer(GL_UNIFORM_BUFFER, ubo), glBufferData(GL_UNIFORM_BUFFER, 16, one, GL_STATIC_DRAW), glBindBufferBase(GL_UNIFORM_BUFFER, 1, ubo);
    GLuint tex;
    const GLubyte px[4] = {255, 0, 0, 255};
    glGenTextures(1, &tex), glBindTexture(GL_TEXTURE_2D, tex), glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
    // Two triangles of one strip that only touch where the index restarts it: the halves left and right of the middle stay empty
    const GLfloat pos[12] = {-1, -1, -0.5f, -1, -1, 1, 0.5f, -1, 1, -1, 1, 1};
    glBindBuffer(GL_ARRAY_BUFFER, buf[0]), glBufferData(GL_ARRAY_BUFFER, sizeof(pos), pos, GL_STATIC_DRAW);
    glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, 0, nullptr), glEnableVertexAttribArray(2);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, buf[1]);
    GLuint q;
    glGenQueries(1, &q);
    for (GLenum type : {GL_UNSIGNED_BYTE, GL_UNSIGNED_SHORT, GL_UNSIGNED_INT}) {
        const uint32_t idx[7] = {0, 1, 2, 0xffffffffu, 3, 4, 5}, size = type == GL_UNSIGNED_BYTE ? 1u : type == GL_UNSIGNED_SHORT ? 2u : 4u;
        uint8_t raw[28];
        for (uint32_t i = 0; i < 7; ++i) std::memcpy(raw + i * size, &idx[i], size); // little-endian host
        glBufferData(GL_ELEMENT_ARRAY_BUFFER, 7 * size, raw, GL_STATIC_DRAW);
        glEnable(GL_PRIMITIVE_RESTART), glPrimitiveRestartIndex(5); // the fixed index takes precedence
        CHECK_ERR(glEnable(GL_PRIMITIVE_RESTART_FIXED_INDEX), GL_NO_ERROR); CHECK(glIsEnabled(GL_PRIMITIVE_RESTART_FIXED_INDEX));
        clear(0, 0, 0, 1);
        CHECK_ERR(glBeginQuery(GL_ANY_SAMPLES_PASSED_CONSERVATIVE, q), GL_NO_ERROR);
        CHECK_ERR(glBeginQuery(GL_ANY_SAMPLES_PASSED, q), GL_INVALID_OPERATION);
        glGetQueryiv(GL_ANY_SAMPLES_PASSED_CONSERVATIVE, GL_CURRENT_QUERY, &v); CHECK(GLuint(v) == q);
        CHECK_ERR(glDrawElements(GL_TRIANGLE_STRIP, 7, type, nullptr), GL_NO_ERROR);
        CHECK_ERR(glEndQuery(GL_ANY_SAMPLES_PASSED_CONSERVATIVE), GL_NO_ERROR); CHECK(query_result(q) == 1u);
        CHECK_PX(0, 0, 0xffff00ffu); CHECK_PX(kW - 1, 0, 0xffff00ffu); CHECK_PX(kW / 2, kH / 2, 0xff000000u); CHECK_PX(kW / 2, 0, 0xff000000u);
        glDisable(GL_PRIMITIVE_RESTART_FIXED_INDEX), glDisable(GL_PRIMITIVE_RESTART);
        glBeginQuery(GL_ANY_SAMPLES_PASSED_CONSERVATIVE, q), glEndQuery(GL_ANY_SAMPLES_PASSED_CONSERVATIVE); CHECK(!query_result(q));
        glDeleteQueries(1, &q), glGenQueries(1, &q);
    }
    // ES shaders link with those of the same version alone
    const char* dfs = "#version 150\nout vec4 c; void main() { c = vec4(1); }";
    const GLuint a = glCreateShader(GL_VERTEX_SHADER), b = glCreateShader(GL_FRAGMENT_SHADER), p = glCreateProgram();
    glShaderSource(a, 1, &vs, nullptr), glCompileShader(a), glShaderSource(b, 1, &dfs, nullptr), glCompileShader(b);
    glAttachShader(p, a), glAttachShader(p, b), glLinkProgram(p);
    glGetShaderiv(b, GL_COMPILE_STATUS, &v); CHECK(v);
    glGetProgramiv(p, GL_LINK_STATUS, &v); CHECK(!v);
    glDeleteShader(a), glDeleteShader(b), glDeleteProgram(p);
    glUseProgram(0), glBindVertexArray(0), glBindBuffer(GL_ARRAY_BUFFER, 0), glBindBuffer(GL_UNIFORM_BUFFER, 0), glBindTexture(GL_TEXTURE_2D, 0);
    glDeleteProgram(pr), glDeleteVertexArrays(1, &vao), glDeleteBuffers(2, buf), glDeleteBuffers(1, &ubo), glDeleteTextures(1, &tex), glDeleteQueries(1, &q);
    CHECK(take_err() == GL_NO_ERROR);
}

// --- GLSL ES 3.10, helper invocations, exchanges of floats, barriers by region (GL_ARB_ES3_1_compatibility) ---
void test_es31() {
    HwScope hw;
    const uint32_t need = abi::kPipeFeat2HelperInput | abi::kPipeFeat2FloatExchange;
    CHECK(listed_ext("GL_ARB_ES3_1_compatibility") == (listed_ext("GL_ARB_ES3_compatibility") && compute_ok() && (ctx().pipe_caps.features2 & need) == need));
    if (!listed_ext("GL_ARB_ES3_1_compatibility")) {
        CHECK_ERR(glMemoryBarrierByRegion(GL_ALL_BARRIER_BITS), GL_INVALID_OPERATION);
        return;
    }
    GLint v = 0;
    GLint64 w = 0;
    glGetInteger64v(GL_MAX_SHADER_STORAGE_BLOCK_SIZE, &w); CHECK(w >= 1 << 27);
    for (const GLbitfield b : std::initializer_list<GLbitfield>{GL_ATOMIC_COUNTER_BARRIER_BIT, GL_FRAMEBUFFER_BARRIER_BIT, GL_SHADER_IMAGE_ACCESS_BARRIER_BIT, GL_SHADER_STORAGE_BARRIER_BIT, GL_TEXTURE_FETCH_BARRIER_BIT, GL_UNIFORM_BARRIER_BIT, GLbitfield(GL_ALL_BARRIER_BITS)})
        CHECK_ERR(glMemoryBarrierByRegion(b), GL_NO_ERROR);
    CHECK_ERR(glMemoryBarrierByRegion(GL_COMMAND_BARRIER_BIT), GL_INVALID_VALUE);
    CHECK_ERR(glMemoryBarrierByRegion(GL_UNIFORM_BARRIER_BIT | GL_ELEMENT_ARRAY_BARRIER_BIT), GL_INVALID_VALUE);
    // The back buffer by its short name, alone
    const GLenum back[2] = {GL_BACK, GL_NONE}, left = GL_BACK_LEFT;
    CHECK_ERR(glDrawBuffers(1, back), GL_NO_ERROR); glGetIntegerv(GL_DRAW_BUFFER, &v); CHECK(v == GL_BACK);
    clear(0, 1, 0, 1); CHECK_PX(1, 1, 0xff00ff00u);
    CHECK_ERR(glDrawBuffers(2, back), GL_INVALID_OPERATION);
    const GLenum second[2] = {GL_NONE, GL_BACK}, front = GL_FRONT;
    CHECK_ERR(glDrawBuffers(2, second), GL_INVALID_OPERATION); CHECK_ERR(glDrawBuffers(1, &front), GL_INVALID_ENUM);
    CHECK_ERR(glGetFramebufferAttachmentParameteriv(GL_FRAMEBUFFER, GL_BACK, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE, &v), GL_NO_ERROR); CHECK(v == GL_FRAMEBUFFER_DEFAULT);
    CHECK_ERR(glDrawBuffers(1, &left), GL_NO_ERROR); glDrawBuffer(GL_BACK);
    // The colour read queries need an image to read
    CHECK_ERR(glGetIntegerv(GL_IMPLEMENTATION_COLOR_READ_FORMAT, &v), GL_NO_ERROR); CHECK(v == GL_RGBA);
    glReadBuffer(GL_NONE); CHECK_ERR(glGetIntegerv(GL_IMPLEMENTATION_COLOR_READ_TYPE, &v), GL_INVALID_OPERATION); glReadBuffer(GL_BACK);
    GLuint fb;
    glGenFramebuffers(1, &fb), glBindFramebuffer(GL_FRAMEBUFFER, fb);
    CHECK_ERR(glGetIntegerv(GL_IMPLEMENTATION_COLOR_READ_FORMAT, &v), GL_INVALID_OPERATION);
    CHECK_ERR(glDrawBuffers(1, back), GL_INVALID_OPERATION);
    glBindFramebuffer(GL_FRAMEBUFFER, 0), glDeleteFramebuffers(1, &fb);
    {   // The diagonal edge has helper invocations; covered pixels are none and see their neighbours through derivatives
        const GLuint p = program("#version 310 es\nvoid main() { gl_Position = vec4(gl_VertexID == 1 ? 1 : -1, gl_VertexID == 2 ? 1 : -1, 0, 1); }",
                                 "#version 310 es\nout highp vec4 o; void main() { highp float h = float(gl_HelperInvocation); o = vec4(h, dFdx(h), dFdy(h), 1); }");
        GLuint vao;
        glGenVertexArrays(1, &vao), glBindVertexArray(vao);
        FloatTarget rt(16, 16);
        glClear(GL_COLOR_BUFFER_BIT), glUseProgram(p), glDrawArrays(GL_TRIANGLES, 0, 3), rt.read();
        int bad = 0, seen = 0;
        auto in = [&](int x, int y) { return rt.at(x, y)[3] != 0; };
        for (int y = 0; y < 16; ++y)
            for (int x = 0; x < 16; ++x) {
                if (!in(x, y)) continue;
                const float* o = rt.at(x, y);
                const float dx = in(x ^ 1, y) ? 0.0f : 1.0f, dy = in(x, y ^ 1) ? 0.0f : 1.0f;
                bad += o[0] != 0 || std::fabs(o[1]) != dx || std::fabs(o[2]) != dy, seen += dx != 0;
            }
        CHECK(bad == 0 && seen > 4);
        glBindVertexArray(0), glDeleteVertexArrays(1, &vao), glUseProgram(0), glDeleteProgram(p);
    }
    {   // Every invocation exchanges the texel of its group: the values go round, one is left in the image
        const GLuint p = compute_program("#version 330\n#extension GL_ARB_ES3_1_compatibility : require\n#extension GL_ARB_compute_shader : require\n#extension GL_ARB_shader_image_load_store : require\n"
            "#extension GL_ARB_shader_storage_buffer_object : require\n#extension GL_ARB_shading_language_420pack : require\nlayout(local_size_x = 8) in; layout(r32f, binding = 0) uniform image2D i;\n"
            "layout(std430, binding = 0) buffer B { float v[]; }; void main() { uvec3 g = gl_WorkGroupID; uint l = gl_LocalInvocationIndex;\n"
            "    v[g.x * 8u + l] = imageAtomicExchange(i, ivec2(g.xy), float(l) + 0.5); }");
        const GLuint q = compute_program("#version 310 es\nlayout(local_size_x = 4) in; layout(r32f, binding = 0) readonly uniform highp image2D i; layout(std430, binding = 0) buffer B { highp float v[]; };\n"
            "shared uint s; void main() { v[gl_GlobalInvocationID.x] = gl_LocalInvocationIndex < 2u ? imageLoad(i, ivec2(gl_LocalInvocationIndex, 0)).x : float(mix(3, 4, gl_LocalInvocationIndex == 3u)); }");
        GLuint t;
        const GLfloat first[2] = {-1.25f, -1.25f};
        glGenTextures(1, &t), glBindTexture(GL_TEXTURE_2D, t), glTexStorage2D(GL_TEXTURE_2D, 1, GL_R32F, 2, 1), glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 2, 1, GL_RED, GL_FLOAT, first);
        CHECK_ERR(glBindImageTexture(0, t, 0, GL_FALSE, 0, GL_READ_WRITE, GL_R32F), GL_NO_ERROR);
        DataBuffer b(GL_SHADER_STORAGE_BUFFER, std::vector<uint32_t>(16, 0));
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, b.id), glUseProgram(p), glDispatchCompute(2, 1, 1), glMemoryBarrier(GL_ALL_BARRIER_BITS);
        const std::vector<uint32_t> r = b.get();
        GLfloat end[2] = {}, sum[2] = {}, f[16];
        std::memcpy(f, r.data(), 64), glGetTexImage(GL_TEXTURE_2D, 0, GL_RED, GL_FLOAT, end);
        for (int i = 0; i < 16; ++i) sum[i / 8] += f[i];
        for (int g = 0; g < 2; ++g) CHECK(sum[g] + end[g] == 32.0f - 1.25f && end[g] >= 0.5f);
        glUseProgram(q), glDispatchCompute(1, 1, 1), glMemoryBarrier(GL_ALL_BARRIER_BITS);
        const std::vector<uint32_t> u = b.get();
        std::memcpy(f, u.data(), 16);
        CHECK(f[0] == end[0] && f[1] == end[1] && f[2] == 3 && f[3] == 4);
        glUseProgram(0), glDeleteProgram(p), glDeleteProgram(q), glBindTexture(GL_TEXTURE_2D, 0), glDeleteTextures(1, &t);
    }
    CHECK(take_err() == GL_NO_ERROR);
}

// Vertices that only write buffers are not skipped without rasterization
void test_discarded_stores() {
    HwScope hw;
    GLint n = 0;
    if (listed_ext("GL_ARB_shader_atomic_counters")) glGetIntegerv(GL_MAX_VERTEX_ATOMIC_COUNTERS, &n);
    if (!n) return;
    const GLuint p = glCreateProgram(), v = shader(GL_VERTEX_SHADER, "#version 140\n#extension GL_ARB_shader_atomic_counters : require\n"
        "layout(binding = 0) uniform atomic_uint c; void main() { atomicCounterIncrement(c); gl_Position = vec4(0); }");
    glAttachShader(p, v), glDeleteShader(v), glLinkProgram(p);
    DataBuffer b(GL_ATOMIC_COUNTER_BUFFER, std::vector<uint32_t>(1, 3));
    glBindBufferBase(GL_ATOMIC_COUNTER_BUFFER, 0, b.id), glUseProgram(p), glEnable(GL_RASTERIZER_DISCARD);
    glDrawArrays(GL_POINTS, 0, 5), glDrawArraysInstanced(GL_TRIANGLES, 0, 3, 2);
    glDisable(GL_RASTERIZER_DISCARD), glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT);
    CHECK(b.get()[0] == 14);
    glUseProgram(0), glDeleteProgram(p);
    CHECK(take_err() == GL_NO_ERROR);
}

// --- Pipeline statistics (GL_ARB_pipeline_statistics_query) ---
GLuint stages_program(std::initializer_list<std::pair<GLenum, const char*>> stages) {
    const GLuint p = glCreateProgram();
    GLint ok = 0;
    for (const auto& s : stages) {
        const GLuint o = shader(s.first, s.second);
        glAttachShader(p, o), glDeleteShader(o);
    }
    glLinkProgram(p), glGetProgramiv(p, GL_LINK_STATUS, &ok);
    CHECK(ok);
    return p;
}

void test_statistics() {
    HwScope hw;
    constexpr int kN = 11;
    constexpr GLenum kT[kN] = {GL_VERTICES_SUBMITTED, GL_PRIMITIVES_SUBMITTED, GL_VERTEX_SHADER_INVOCATIONS, GL_CLIPPING_INPUT_PRIMITIVES, GL_CLIPPING_OUTPUT_PRIMITIVES, GL_FRAGMENT_SHADER_INVOCATIONS,
                               GL_GEOMETRY_SHADER_INVOCATIONS, GL_GEOMETRY_SHADER_PRIMITIVES_EMITTED, GL_TESS_CONTROL_SHADER_PATCHES, GL_TESS_EVALUATION_SHADER_INVOCATIONS, GL_COMPUTE_SHADER_INVOCATIONS};
    enum { kVerts, kPrims, kVs, kClipIn, kClipOut, kFs, kGs, kGsOut, kTcs, kTes, kCs };
    const bool on = listed_ext("GL_ARB_pipeline_statistics_query"), tess = listed_ext("GL_ARB_tessellation_shader"), comp = listed_ext("GL_ARB_compute_shader");
    CHECK(on == !!(ctx().pipe_caps.features2 & abi::kPipeFeat2PipelineStats));
    GLuint q[kN];
    GLint v = 0;
    glGenQueries(kN, q);
    auto have = [&](int i) { return on && (i < kGs || (i <= kGsOut ? gs_ok() : i <= kTes ? tess : comp)); };
    for (int i = 0; i < kN; ++i) {
        const GLenum e = have(i) ? GL_NO_ERROR : GL_INVALID_ENUM;
        CHECK_ERR(glGetQueryiv(kT[i], GL_QUERY_COUNTER_BITS, &v), e); CHECK(!have(i) || v >= 32);
        CHECK_ERR(glBeginQuery(kT[i], q[i]), e); CHECK_ERR(glGetQueryiv(kT[i], GL_CURRENT_QUERY, &v), e); CHECK(!have(i) || v == GLint(q[i]));
        CHECK_ERR(glBeginQuery(kT[i], q[i]), have(i) ? GL_INVALID_OPERATION : GL_INVALID_ENUM);
    }
    for (int i = 0; i < kN; ++i) CHECK_ERR(glEndQuery(kT[i]), have(i) ? GL_NO_ERROR : GL_INVALID_ENUM);
    if (!on) return glDeleteQueries(kN, q);
    CHECK_ERR(glEndQuery(kT[0]), GL_INVALID_OPERATION);
    CHECK_ERR(glBeginQuery(kT[1], q[0]), GL_INVALID_OPERATION); // another target
    if (listed_ext("GL_ARB_transform_feedback3")) CHECK_ERR(glBeginQueryIndexed(kT[0], 1, q[0]), GL_INVALID_VALUE);
    CHECK_ERR(glBeginConditionalRender(q[0], GL_QUERY_WAIT), GL_INVALID_OPERATION);
    GLuint64 n[kN];
    auto count = [&](auto&& draw) {
        for (int i = 0; i < kN; ++i) if (have(i)) glBeginQuery(kT[i], q[i]);
        draw();
        for (int i = 0; i < kN; ++i) if (have(i)) glEndQuery(kT[i]);
        for (int i = 0; i < kN; ++i) n[i] = 0;
        for (int i = 0; i < kN; ++i) if (have(i)) glGetQueryObjectui64v(q[i], GL_QUERY_RESULT, &n[i]);
    };
    auto none = [&] { for (const GLuint64 x : n) if (x) return false; return true; };
    const char* fs = "#version 150\nout vec4 o; void main() { o = vec4(1); }";
    const GLuint p = program("#version 150\nvoid main() { gl_Position = vec4((gl_VertexID & 1) * 2 - 1, (gl_VertexID >> 1 & 1) * 2 - 1, 0, 1); }", fs);
    FloatTarget rt(8, 8);
    GLuint vao;
    glGenVertexArrays(1, &vao), glBindVertexArray(vao), glUseProgram(p);
    count([] {}); CHECK(none());
    // Not draws of the application
    GLuint t;
    const GLuint px[4] = {1, 2, 3, 4};
    glGenTextures(1, &t), glBindTexture(GL_TEXTURE_2D, t), glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    count([&] { glClear(GL_COLOR_BUFFER_BIT), glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 2, 2, GL_RGBA, GL_UNSIGNED_BYTE, px), glGenerateMipmap(GL_TEXTURE_2D), glBlitFramebuffer(0, 0, 2, 2, 4, 4, 8, 8, GL_COLOR_BUFFER_BIT, GL_NEAREST); });
    CHECK(none());
    glBindTexture(GL_TEXTURE_2D, 0), glDeleteTextures(1, &t);
    count([] { glDrawArrays(GL_TRIANGLE_STRIP, 0, 4); });
    CHECK(n[kVerts] == 4 && n[kPrims] == 2 && n[kVs] >= 4 && n[kClipIn] == 2 && n[kClipOut] >= 2 && n[kFs] >= 64 && !n[kTcs] && !n[kTes] && !n[kCs]);
    count([] { glDrawArrays(GL_TRIANGLE_STRIP, 0, 4), glDrawArraysInstanced(GL_POINTS, 0, 3, 5); });
    CHECK(n[kVerts] == 19 && n[kPrims] == 17 && n[kClipIn] == 17);
    // Results in a buffer, and the target of the object
    if (listed_ext("GL_ARB_query_buffer_object")) {
        DataBuffer b(GL_QUERY_BUFFER, {7, 7, 7});
        glGetQueryObjectuiv(q[kPrims], GL_QUERY_RESULT, reinterpret_cast<GLuint*>(4)), glBindBuffer(GL_QUERY_BUFFER, 0);
        const std::vector<uint32_t> r = b.get();
        CHECK(r[0] == 7 && r[1] == 17 && r[2] == 7); glBindBuffer(GL_QUERY_BUFFER, 0);
    }
    glEnable(GL_RASTERIZER_DISCARD), count([] { glDrawArrays(GL_TRIANGLES, 0, 3); }), glDisable(GL_RASTERIZER_DISCARD);
    CHECK(n[kVerts] == 3 && n[kPrims] == 1 && n[kVs] >= 3 && !n[kFs]);
    {
        const GLushort idx[7] = {0, 1, 2, 0xffff, 1, 2, 3};
        glEnable(GL_PRIMITIVE_RESTART), glPrimitiveRestartIndex(0xffff);
        DataBuffer b(GL_ELEMENT_ARRAY_BUFFER, {0, 0, 0, 0});
        glBufferSubData(GL_ELEMENT_ARRAY_BUFFER, 0, sizeof(idx), idx);
        count([] { glDrawElements(GL_TRIANGLE_STRIP, 7, GL_UNSIGNED_SHORT, nullptr); });
        CHECK(n[kVerts] == 6 && n[kPrims] == 2 && n[kVs] >= 4);
        glDisable(GL_PRIMITIVE_RESTART);
    }
    const char* vs = "#version 150\nvoid main() { gl_Position = vec4(gl_VertexID == 1 ? 3 : -1, gl_VertexID == 2 ? 3 : -1, 0, 1); }";
    if (have(kGs)) {
        const GLuint g = stages_program({{GL_VERTEX_SHADER, vs}, {GL_FRAGMENT_SHADER, fs}, {GL_GEOMETRY_SHADER, "#version 150\nlayout(triangles) in; layout(points, max_vertices = 3) out;\n"
            "void main() { for (int i = 0; i < 3; ++i) { gl_Position = vec4(0, 0, 0, 1); EmitVertex(); EndPrimitive(); } }"}});
        glUseProgram(g), count([] { glDrawArraysInstanced(GL_TRIANGLES, 0, 3, 4); });
        CHECK(n[kGs] == 4 && n[kGsOut] == 12 && n[kPrims] == 4 && n[kClipIn] == 12);
        glDeleteProgram(g);
    }
    if (tess) {
        const GLuint g = stages_program({{GL_VERTEX_SHADER, vs}, {GL_FRAGMENT_SHADER, fs},
            {GL_TESS_CONTROL_SHADER, "#version 150\n#extension GL_ARB_tessellation_shader : require\nlayout(vertices = 3) out; void main() { gl_out[gl_InvocationID].gl_Position = gl_in[gl_InvocationID].gl_Position;\n"
             "    gl_TessLevelOuter[0] = gl_TessLevelOuter[1] = gl_TessLevelOuter[2] = gl_TessLevelInner[0] = 1.0; }"},
            {GL_TESS_EVALUATION_SHADER, "#version 150\n#extension GL_ARB_tessellation_shader : require\nlayout(triangles) in; void main() { gl_Position = gl_TessCoord.x * gl_in[0].gl_Position + gl_TessCoord.y * gl_in[1].gl_Position + gl_TessCoord.z * gl_in[2].gl_Position; }"}});
        glPatchParameteri(GL_PATCH_VERTICES, 3), glUseProgram(g), count([] { glDrawArraysInstanced(GL_PATCHES, 0, 3, 2); });
        CHECK(n[kTcs] == 2 && n[kTes] >= 6 && n[kPrims] == 2 && n[kVerts] == 6 && n[kClipIn] == 2);
        glDeleteProgram(g);
    }
    if (comp) {
        const GLuint c = compute_program("#version 150\n#extension GL_ARB_compute_shader : require\n#extension GL_ARB_shader_storage_buffer_object : require\n"
                                         "layout(local_size_x = 4) in; layout(std430) buffer B { uint v; }; void main() { v = 1u; }");
        DataBuffer b(GL_SHADER_STORAGE_BUFFER, {0});
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, b.id), glUseProgram(c), count([] { glDispatchCompute(3, 2, 1); });
        CHECK(n[kCs] == 24 && !n[kVerts] && !n[kFs]);
        glDeleteProgram(c);
    }
    glUseProgram(0), glBindVertexArray(0), glDeleteVertexArrays(1, &vao), glDeleteProgram(p), glDeleteQueries(kN, q);
    CHECK(take_err() == GL_NO_ERROR);
}

void test_gl46() {
    test_map_alignment();
    test_cond_inverted();
    test_context_flags();
    test_derivative_control();
    test_texture_samples();
    test_group_vote();
    test_texture_barrier();
    test_indirect_count();
    test_overflow_queries();
    test_es3(), test_es31(), test_discarded_stores(), test_statistics();
    test_etc2();
    const uint32_t f2 = ctx().pipe_caps.features2; // without the formats in the pipe: decoded at upload
    ctx().pipe_caps.features2 &= ~abi::kPipeFeat2TexEtc2;
    test_etc2();
    ctx().pipe_caps.features2 = f2;
}
