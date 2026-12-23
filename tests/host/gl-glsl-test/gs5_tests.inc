// GL_ARB_gpu_shader5 and vertex streams: included by gl_glsl_test.cc inside its namespace
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#define G5 "#version 150\n#extension GL_ARB_gpu_shader5 : require\n"

GLuint gs5_buffer(GLuint index, GLsizeiptr bytes) {
    GLuint b = 0;
    std::vector<float> fill(static_cast<size_t>(bytes) / 4, -1.0f);
    glGenBuffers(1, &b), glBindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER, index, b);
    glBufferData(GL_TRANSFORM_FEEDBACK_BUFFER, bytes, fill.data(), GL_STREAM_READ);
    return b;
}
void gs5_expect(GLuint buf, std::initializer_list<float> want, int line) {
    std::vector<float> got(want.size());
    glBindBuffer(GL_ARRAY_BUFFER, buf), glGetBufferSubData(GL_ARRAY_BUFFER, 0, static_cast<GLsizeiptr>(got.size() * 4), got.data());
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    size_t i = 0;
    for (float w : want) {
        if (got[i] != w) std::printf("  line %d: [%zu] %g want %g\n", line, i, double(got[i]), double(w));
        CHECK(got[i] == w);
        ++i;
    }
}
GLuint gs5_result(GLuint q) {
    GLuint n = ~0u;
    glGetQueryObjectuiv(q, GL_QUERY_RESULT, &n);
    return n;
}

void test_gs5_state() {
    CHECK(listed_ext("GL_ARB_gpu_shader5"));
    CHECK(get_int(GL_MAX_VERTEX_STREAMS) == 4 && get_int(GL_MAX_GEOMETRY_SHADER_INVOCATIONS) == 32 && get_int(GL_FRAGMENT_INTERPOLATION_OFFSET_BITS) == 4);
    float lo = 0, hi = 0;
    glGetFloatv(GL_MIN_FRAGMENT_INTERPOLATION_OFFSET, &lo), glGetFloatv(GL_MAX_FRAGMENT_INTERPOLATION_OFFSET, &hi);
    CHECK(lo == -0.5f && hi == 0.5f);
    const GLuint p = tess_program(V15 "void main() { gl_Position = vec4(0); }", nullptr, nullptr,
                                  G5 "layout(points, invocations = 5) in; layout(points, max_vertices = 1) out; void main() { gl_Position = vec4(gl_InvocationID); EmitVertex(); }", kTessFs, {}, false);
    CHECK(prog_int(p, GL_LINK_STATUS) == 0); // the fragment shader reads col
    const GLuint r = tess_program(V15 "void main() { gl_Position = vec4(0); }", nullptr, nullptr,
                                  G5 "layout(points, invocations = 5) in; layout(points, max_vertices = 1) out; void main() { gl_Position = vec4(gl_InvocationID); EmitVertex(); }", nullptr);
    CHECK(prog_int(r, GL_GEOMETRY_SHADER_INVOCATIONS) == 5 && prog_int(r, GL_GEOMETRY_VERTICES_OUT) == 1);
    glDeleteProgram(p), glDeleteProgram(r);
    GLuint q = 0;
    glGenQueries(1, &q);
    CHECK_ERR(glBeginQueryIndexed(GL_PRIMITIVES_GENERATED, 4, q), GL_INVALID_VALUE);
    CHECK_ERR(glBeginQueryIndexed(GL_SAMPLES_PASSED, 1, q), GL_INVALID_VALUE);
    glBeginQueryIndexed(GL_PRIMITIVES_GENERATED, 3, q);
    GLint cur[2] = {-1, -1};
    glGetQueryIndexediv(GL_PRIMITIVES_GENERATED, 3, GL_CURRENT_QUERY, cur), glGetQueryiv(GL_PRIMITIVES_GENERATED, GL_CURRENT_QUERY, cur + 1);
    CHECK(cur[0] == static_cast<GLint>(q) && cur[1] == 0);
    CHECK_ERR(glEndQuery(GL_PRIMITIVES_GENERATED), GL_INVALID_OPERATION);
    glEndQueryIndexed(GL_PRIMITIVES_GENERATED, 3);
    CHECK(gs5_result(q) == 0);
    CHECK_ERR(glDrawTransformFeedbackStream(GL_POINTS, 0, 4), GL_INVALID_VALUE);
    glDeleteQueries(1, &q);
    CHECK(take_err() == GL_NO_ERROR);
}

// Stream 0 gets a vertex, stream 1 two of every invocation, stream 3 one of every second input
void test_gs5_streams() {
    const char* vs = V15 "out int id; void main() { id = gl_VertexID; gl_Position = vec4(0, 0, 0, 1); }";
    const char* gs = G5 "layout(points, invocations = 2) in; layout(points, max_vertices = 4) out; in int id[];\n"
                        "layout(stream = 0) out float a; layout(stream = 1) out vec2 b; layout(stream = 3) out float d;\n"
                        "void main() { float n = float(10 * id[0] + gl_InvocationID); a = n; gl_Position = gl_in[0].gl_Position; EmitVertex(); EndPrimitive();\n"
                        "  for (int i = 0; i < 2; ++i) { b = vec2(100.0 + n, i); EmitStreamVertex(1); EndStreamPrimitive(1); }\n"
                        "  if (gl_InvocationID == 0 && (id[0] & 1) == 1) { d = 200.0 + n; EmitStreamVertex(3); } }";
    const GLuint p = glCreateProgram();
    glAttachShader(p, shader(GL_VERTEX_SHADER, vs)), glAttachShader(p, shader(GL_GEOMETRY_SHADER, gs));
    glAttachShader(p, shader(GL_FRAGMENT_SHADER, V15 "in float a; out vec4 o; void main() { o = vec4(a); }"));
    const char* names[] = {"a", "gl_NextBuffer", "b", "gl_NextBuffer", "d"};
    glTransformFeedbackVaryings(p, 5, names, GL_INTERLEAVED_ATTRIBS), glLinkProgram(p);
    CHECK(prog_int(p, GL_LINK_STATUS) == 1);
    const char* mixed[] = {"a", "b"};
    const GLuint bad = glCreateProgram();
    glAttachShader(bad, shader(GL_VERTEX_SHADER, vs)), glAttachShader(bad, shader(GL_GEOMETRY_SHADER, gs));
    glTransformFeedbackVaryings(bad, 2, mixed, GL_INTERLEAVED_ATTRIBS), glLinkProgram(bad);
    CHECK(prog_int(bad, GL_LINK_STATUS) == 0);
    glDeleteProgram(bad);

    GLuint buf[3] = {gs5_buffer(0, 64), gs5_buffer(1, 5 * 8), gs5_buffer(2, 64)}, q[8];
    glGenQueries(8, q), glUseProgram(p);
    for (GLuint s = 0; s < 4; ++s)
        glBeginQueryIndexed(GL_PRIMITIVES_GENERATED, s, q[s]), glBeginQueryIndexed(GL_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN, s, q[4 + s]);
    glBeginTransformFeedback(GL_POINTS);
    glDrawArrays(GL_POINTS, 0, 1), glDrawArrays(GL_POINTS, 1, 1); // the second goes on where the first ended
    glPauseTransformFeedback(), glDrawArrays(GL_POINTS, 0, 1), glResumeTransformFeedback();
    glEndTransformFeedback();
    for (GLuint s = 0; s < 4; ++s) glEndQueryIndexed(GL_PRIMITIVES_GENERATED, s), glEndQueryIndexed(GL_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN, s);
    gs5_expect(buf[0], {0, 1, 10, 11, -1}, __LINE__);
    gs5_expect(buf[1], {100, 0, 100, 1, 101, 0, 101, 1, 110, 0}, __LINE__); // full after five vertices, the others go on
    gs5_expect(buf[2], {210, -1}, __LINE__);
    const GLuint want[8] = {6, 12, 0, 1, 4, 5, 0, 1};
    for (int i = 0; i < 8; ++i) {
        const GLuint n = gs5_result(q[i]);
        if (n != want[i]) std::printf("  query %d: %u want %u\n", i, n, want[i]);
        CHECK(n == want[i]);
    }
    // Vertices of a stream as the source of a draw
    const GLuint plain = program(V15 "void main() { gl_Position = vec4(0, 0, 0, 1); }", V15 "out vec4 o; void main() { o = vec4(1); }");
    glUseProgram(plain);
    for (GLuint s : {0u, 1u, 3u}) {
        glBeginQuery(GL_PRIMITIVES_GENERATED, q[0]), glDrawTransformFeedbackStream(GL_POINTS, 0, s), glEndQuery(GL_PRIMITIVES_GENERATED);
        CHECK(gs5_result(q[0]) == want[4 + s]);
    }
    glUseProgram(0), glDeleteProgram(plain), glDeleteProgram(p), glDeleteQueries(8, q), glDeleteBuffers(3, buf);
    CHECK(take_err() == GL_NO_ERROR);
}

// A driver that counts a different number of primitives in every stream
struct StreamQuery {
    abi::PipeQueryType type;
    uint32_t stream;
    uint64_t value = 0;
    bool open = false;
};
std::vector<StreamQuery*> g_stream_queries;
abi::PipeCaps g_stream_caps;
uint32_t g_stream_clashes = 0, g_uncounted = 0;

void test_gs5_driver_queries() {
    if (g_hw || g_sw) return; // these have hooks of their own
    const fb::FbDev saved = g_dev;
    gpusrv::pipe_caps(&g_dev, g_stream_caps);
    g_dev.pipe_caps = [](fb::FbDev*, abi::PipeCaps& c) { c = g_stream_caps; };
    g_dev.pipe_shader_create = [](fb::FbDev*, const gpu::shader::Module&) { return reinterpret_cast<gpu::pipe::Shader*>(&g_stream_caps); };
    g_dev.pipe_shader_destroy = [](fb::FbDev*, gpu::pipe::Shader*) {};
    g_dev.pipe_clear = fake_pipe_clear, g_dev.pipe_blit = fake_pipe_blit;
    g_dev.pipe_draw = [](fb::FbDev*, gpu::pipe::State& st, const gpu::pipe::Draw&) {
        bool any = false;
        for (StreamQuery* a : g_stream_queries) {
            if (!a->open) continue;
            any |= a->type != abi::PipeQueryType::kSamplesPassed;
            for (const StreamQuery* b : g_stream_queries) g_stream_clashes += a != b && b->open && a->type == b->type && a->stream == b->stream;
            a->value += a->type == abi::PipeQueryType::kPrimsGenerated ? a->stream + 1 : 10 * (a->stream + 1);
        }
        g_uncounted += any != st.count_prims;
        return true;
    };
    g_dev.pipe_query_create = [](fb::FbDev*, abi::PipeQueryType t, uint32_t stream) {
        g_stream_queries.push_back(new StreamQuery{t, stream});
        return reinterpret_cast<gpu::pipe::Query*>(g_stream_queries.back());
    };
    g_dev.pipe_query_destroy = [](fb::FbDev*, gpu::pipe::Query* q) {
        auto* s = reinterpret_cast<StreamQuery*>(q);
        std::erase(g_stream_queries, s), delete s;
    };
    g_dev.pipe_query_begin = [](fb::FbDev*, gpu::pipe::Query* q) { return reinterpret_cast<StreamQuery*>(q)->open = true; };
    g_dev.pipe_query_end = [](fb::FbDev*, gpu::pipe::Query* q) {
        const bool was = reinterpret_cast<StreamQuery*>(q)->open;
        return reinterpret_cast<StreamQuery*>(q)->open = false, was;
    };
    g_dev.pipe_query_result = [](fb::FbDev*, gpu::pipe::Query* q, bool, uint64_t& v) {
        return v = reinterpret_cast<StreamQuery*>(q)->value, fb::QueryState::kReady;
    };
    g_vram_view = true;
    const GLuint p = glCreateProgram();
    glAttachShader(p, shader(GL_VERTEX_SHADER, V15 "void main() { gl_Position = vec4(0, 0, 0, 1); }"));
    glAttachShader(p, shader(GL_GEOMETRY_SHADER, G5 "layout(points) in; layout(points, max_vertices = 4) out; layout(stream = 2) out float a;\n"
                                                 "void main() { gl_Position = vec4(0); EmitVertex(); a = 1.0; EmitStreamVertex(2); }"));
    glAttachShader(p, shader(GL_FRAGMENT_SHADER, V15 "out vec4 o; void main() { o = vec4(1); }"));
    glLinkProgram(p), glUseProgram(p);
    CHECK(prog_int(p, GL_LINK_STATUS) == 1);
    using Op = abi::GpuCmdOp;
    constexpr uint32_t kId = 0x7000;
    const auto type = [](uint32_t i) { return uint32_t(i < 4 ? abi::PipeQueryType::kPrimsGenerated : abi::PipeQueryType::kPrimsWritten) | i % 4 << 8; };
    const auto draw = [] { glDrawArrays(GL_POINTS, 0, 1), glFlush(); };
    draw();
    for (uint32_t i = 0; i < 8; ++i) query_cmd(Op::kPipeQueryBegin, kId + i, type(i));
    draw();
    for (uint32_t i = 1; i < 8; i += 2) query_cmd(Op::kPipeQueryEnd, kId + i); // the others go on
    draw(), draw();
    for (uint32_t i = 0; i < 8; i += 2) query_cmd(Op::kPipeQueryEnd, kId + i);
    draw();
    query_cmd(Op::kPipeQueryBegin, kId + 7, type(7), abi::kPipeQueryResume), draw(), query_cmd(Op::kPipeQueryEnd, kId + 7);
    flush_cs();
    for (uint32_t i = 0; i < 8; ++i) {
        uint64_t n = 0;
        const uint64_t want = (i < 4 ? 1u : 10u) * (i % 4 + 1) * (i == 7 ? 2 : i % 2 ? 1 : 3);
        CHECK(query_poll(kId + i, true, n) == QueryPoll::kReady);
        if (n != want) std::printf("  query %u: %llu want %llu\n", i, (unsigned long long)n, (unsigned long long)want);
        CHECK(n == want);
    }
    CHECK(g_stream_queries.size() == 8 && !g_stream_clashes && !g_uncounted);
    for (uint32_t i = 0; i < 8; ++i) query_cmd(Op::kPipeQueryDestroy, kId + i);
    glUseProgram(0), glDeleteProgram(p), glFinish();
    CHECK(take_err() == GL_NO_ERROR);
    for (const StreamQuery* q : g_stream_queries) CHECK(q->type == abi::PipeQueryType::kFence);
    g_vram_view = false, g_dev = saved;
}

void test_gs5_draw() {
    glViewport(0, 0, kW, kH);
    const float tri[6] = {-1, -1, 3, -1, -1, 3};
    glEnableVertexAttribArray(0), glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, tri);
    const char* vs = V15 "in vec4 pos; out vec2 w; out vec2 arr[3]; void main() { gl_Position = pos; w = pos.xy; arr[0] = pos.xy; arr[1] = pos.yx; arr[2] = vec2(1.0); }";
    // Offsets of an interpolant move along the window axes, y up, whatever the origin of gl_FragCoord
    for (const char* origin : {"", "layout(origin_upper_left) in vec4 gl_FragCoord;\n"}) {
        const std::string fs = std::string(G5) + "in vec2 w; in vec2 arr[3]; uniform vec2 size; uniform int k; out vec4 o;\n" + origin +
            "bool near(vec2 a, vec2 b) { return all(lessThan(abs(a - b), vec2(1e-4))); }\n"
            "void main() { vec2 px = 2.0 / size; bool ok = near(interpolateAtOffset(w, vec2(0.25, -0.5)), w + px * vec2(0.25, -0.5));\n"
            "  ok = ok && near(interpolateAtOffset(arr[k], vec2(0.0, 0.25)), w.yx + px.yx * vec2(0.25, 0.0)) && near(interpolateAtCentroid(w), w) && near(interpolateAtSample(w, 0), w);\n"
            "  ok = ok && gl_SampleMaskIn[0] == 1 && gl_FragCoord.x > 0.0; o = ok ? vec4(0, 1, 0, 1) : vec4(1, 0, 0, 1); }";
        const GLuint p = program(vs, fs.c_str());
        glUseProgram(p), glUniform2f(glGetUniformLocation(p, "size"), kW, kH), glUniform1i(glGetUniformLocation(p, "k"), 1);
        clear(0, 0, 1, 1), glDrawArrays(GL_TRIANGLES, 0, 3), glFinish();
        CHECK_PX(40, 20, 0xff00ff00u);
        CHECK_PX(3, 60, 0xff00ff00u);
        glUseProgram(0), glDeleteProgram(p);
    }
    // Samples where glGetMultisamplefv puts them
    GLuint rb, fbo;
    glGenRenderbuffers(1, &rb), glGenFramebuffers(1, &fbo), glBindRenderbuffer(GL_RENDERBUFFER, rb);
    glRenderbufferStorageMultisample(GL_RENDERBUFFER, 4, GL_RGBA8, kW, kH);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo), glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, rb);
    const GLuint sp = program(vs, G5 "in vec2 w; in vec2 arr[3]; uniform vec2 size, pos[4]; uniform int n; out vec4 o; void main() { bool ok = true; vec2 mid = interpolateAtOffset(w, vec2(0.0));\n"
                                     "  for (int i = 0; i < n; ++i) ok = ok && all(lessThan(abs(interpolateAtSample(w, i) - mid - 2.0 / size * (pos[i] - 0.5)), vec2(1e-4))); o = ok ? vec4(0, 1, 0, 1) : vec4(1, 0, 0, 1); }");
    glUseProgram(sp), glUniform2f(glGetUniformLocation(sp, "size"), kW, kH), glUniform1i(glGetUniformLocation(sp, "n"), 4);
    float at[8];
    for (GLuint i = 0; i < 4; ++i) glGetMultisamplefv(GL_SAMPLE_POSITION, i, at + 2 * i);
    glUniform2fv(glGetUniformLocation(sp, "pos"), 4, at);
    clear(0, 0, 1, 1), glDrawArrays(GL_TRIANGLES, 0, 3);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0), glBlitFramebuffer(0, 0, kW, kH, 0, 0, kW, kH, GL_COLOR_BUFFER_BIT, GL_NEAREST), glFinish();
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    CHECK_PX(40, 20, 0xff00ff00u);
    // Without multisample rasterization gl_SampleMaskIn has bit 0 alone (OpenGL 4.6 section 15.2.2)
    const GLuint one = program(vs, G5 "in vec2 w; in vec2 arr[3]; out vec4 o; void main() { int m[2]; m[1] = gl_SampleMaskIn[0]; o = m[1] == 1 ? vec4(0, 1, 0, 1) : vec4(1, 0, 0, 1); }");
    glBindFramebuffer(GL_FRAMEBUFFER, fbo), glUseProgram(one), glDisable(GL_MULTISAMPLE), clear(0, 0, 1, 1), glDrawArrays(GL_TRIANGLES, 0, 3), glEnable(GL_MULTISAMPLE);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0), glBlitFramebuffer(0, 0, kW, kH, 0, 0, kW, kH, GL_COLOR_BUFFER_BIT, GL_NEAREST), glFinish();
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    CHECK_PX(40, 20, 0xff00ff00u);
    glDeleteProgram(one);
    glUseProgram(0), glDeleteProgram(sp), glDeleteFramebuffers(1, &fbo), glDeleteRenderbuffers(1, &rb);
    // Samplers and uniform blocks picked by a uniform
    const GLuint p = program("#version 150\nin vec4 pos; void main() { gl_Position = pos; }",
                             G5 "uniform sampler2D s[3]; uniform B { vec4 a; float f[2]; } b[3]; uniform int k; out vec4 o; void main() { o = texture(s[k], vec2(0.5)) + b[k].a + vec4(0, 0, b[k].f[k - 1], 0); }");
    GLuint tex[3], ubo[3];
    glGenTextures(3, tex), glGenBuffers(3, ubo), glUseProgram(p);
    const GLint unit[3] = {0, 1, 2};
    glUniform1iv(glGetUniformLocation(p, "s"), 3, unit);
    for (GLuint i = 0; i < 3; ++i) {
        const uint8_t texel[4] = {static_cast<uint8_t>(i == 1 ? 255 : 0), 0, 0, 255};
        glActiveTexture(GL_TEXTURE0 + i), glBindTexture(GL_TEXTURE_2D, tex[i]);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST), glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, texel);
        const float data[12] = {0, i == 2 ? 1.0f : 0.0f, 0, 0, i == 1 ? 1.0f : 0.0f, 0, 0, 0, i == 2 ? 1.0f : 0.0f, 0, 0, 0};
        glBindBufferBase(GL_UNIFORM_BUFFER, i, ubo[i]), glBufferData(GL_UNIFORM_BUFFER, sizeof(data), data, GL_STATIC_DRAW);
        const std::string name = "B[" + std::to_string(i) + "]";
        glUniformBlockBinding(p, glGetUniformBlockIndex(p, name.c_str()), i);
    }
    for (int k = 1; k < 3; ++k) {
        glUniform1i(glGetUniformLocation(p, "k"), k);
        clear(0, 0, 0, 1), glDrawArrays(GL_TRIANGLES, 0, 3), glFinish();
        CHECK_PX(40, 20, k == 1 ? 0xffff00ffu : 0xff00ffffu);
    }
    glActiveTexture(GL_TEXTURE0), glUseProgram(0), glDeleteProgram(p), glDeleteTextures(3, tex), glDeleteBuffers(3, ubo);
    glDisableVertexAttribArray(0);
    CHECK(take_err() == GL_NO_ERROR);
}

void test_gpu_shader5() {
    HwScope hw;
    test_gs5_state();
    test_gs5_streams();
    test_gs5_driver_queries();
    test_gs5_draw();
    state_changed(kSgAll);
}
