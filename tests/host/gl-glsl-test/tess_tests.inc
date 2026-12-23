// Tessellation shaders (OpenGL 4.0): included by gl_glsl_test.cc inside its namespace
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#define TS "#version 150\n#extension GL_ARB_tessellation_shader : require\n"
constexpr const char* kTessVs = V15 "in vec4 pos; void main() { gl_Position = pos; }";
constexpr const char* kTessFs = V15 "in vec4 col; out vec4 o; void main() { o = col; }";
constexpr const char* kTessTc = TS "layout(vertices = 3) out; uniform float level; void main() { gl_out[gl_InvocationID].gl_Position = gl_in[gl_InvocationID].gl_Position;\n"
                                   "  gl_TessLevelOuter[0] = gl_TessLevelOuter[1] = gl_TessLevelOuter[2] = gl_TessLevelInner[0] = level; }";
constexpr const char* kTessTe = TS "layout(triangles) in; out vec4 col; void main() {\n"
                                   "  gl_Position = gl_TessCoord.x * gl_in[0].gl_Position + gl_TessCoord.y * gl_in[1].gl_Position + gl_TessCoord.z * gl_in[2].gl_Position;\n"
                                   "  col = vec4(0, 1, 0, 1); }";

GLuint tess_program(const char* vs, const char* tc, const char* te, const char* gs, const char* fs, std::initializer_list<const char*> names = {}, bool links = true) {
    const GLuint p = glCreateProgram();
    const GLenum type[5] = {GL_VERTEX_SHADER, GL_TESS_CONTROL_SHADER, GL_TESS_EVALUATION_SHADER, GL_GEOMETRY_SHADER, GL_FRAGMENT_SHADER};
    const char* src[5] = {vs, tc, te, gs, fs};
    for (int i = 0; i < 5; ++i)
        if (src[i]) glAttachShader(p, shader(type[i], src[i]));
    glBindAttribLocation(p, 0, "pos");
    if (names.size()) glTransformFeedbackVaryings(p, static_cast<GLsizei>(names.size()), names.begin(), GL_INTERLEAVED_ATTRIBS);
    glLinkProgram(p);
    GLint ok = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    CHECK(!ok == !links);
    if (!ok && links) {
        char log[512];
        glGetProgramInfoLog(p, sizeof(log), nullptr, log), std::printf("  %s\n", log);
    }
    return p;
}

GLint get_int(GLenum e) {
    GLint v = -77;
    glGetIntegerv(e, &v);
    return v;
}
GLint prog_int(GLuint p, GLenum e) {
    GLint v = -77;
    glGetProgramiv(p, e, &v);
    return v;
}

void test_tess_state() {
    CHECK(listed_ext("GL_ARB_tessellation_shader"));
    CHECK(get_int(GL_PATCH_VERTICES) == 3);
    CHECK(get_int(GL_MAX_PATCH_VERTICES) >= 32 && get_int(GL_MAX_TESS_GEN_LEVEL) >= 64);
    for (GLenum e : {GL_MAX_TESS_CONTROL_UNIFORM_COMPONENTS, GL_MAX_TESS_EVALUATION_UNIFORM_COMPONENTS}) CHECK(get_int(e) >= 1024);
    for (GLenum e : {GL_MAX_TESS_CONTROL_TEXTURE_IMAGE_UNITS, GL_MAX_TESS_EVALUATION_TEXTURE_IMAGE_UNITS}) CHECK(get_int(e) >= 16);
    for (GLenum e : {GL_MAX_TESS_CONTROL_UNIFORM_BLOCKS, GL_MAX_TESS_EVALUATION_UNIFORM_BLOCKS}) CHECK(get_int(e) >= 12);
    CHECK(get_int(GL_MAX_TESS_PATCH_COMPONENTS) >= 120 && get_int(GL_MAX_TESS_CONTROL_TOTAL_OUTPUT_COMPONENTS) >= 4096);
    CHECK(get_int(GL_MAX_TESS_CONTROL_OUTPUT_COMPONENTS) >= 128 && get_int(GL_MAX_TESS_EVALUATION_INPUT_COMPONENTS) >= 128);
    CHECK(get_int(GL_MAX_COMBINED_UNIFORM_BLOCKS) >= 60 && get_int(GL_MAX_UNIFORM_BUFFER_BINDINGS) >= 60);
    CHECK(get_int(GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS) >= 80);
    CHECK(take_err() == GL_NO_ERROR);
    CHECK_ERR(glPatchParameteri(GL_PATCH_VERTICES, 0), GL_INVALID_VALUE);
    CHECK_ERR(glPatchParameteri(GL_PATCH_VERTICES, get_int(GL_MAX_PATCH_VERTICES) + 1), GL_INVALID_VALUE);
    CHECK_ERR(glPatchParameteri(GL_PATCH_DEFAULT_OUTER_LEVEL, 1), GL_INVALID_ENUM);
    const float lv[4] = {1, 2, 3, 4};
    CHECK_ERR(glPatchParameterfv(GL_PATCH_VERTICES, lv), GL_INVALID_ENUM);
    glPatchParameterfv(GL_PATCH_DEFAULT_OUTER_LEVEL, lv), glPatchParameterfv(GL_PATCH_DEFAULT_INNER_LEVEL, lv + 2);
    float got[6] = {};
    glGetFloatv(GL_PATCH_DEFAULT_OUTER_LEVEL, got), glGetFloatv(GL_PATCH_DEFAULT_INNER_LEVEL, got + 4);
    CHECK(got[0] == 1 && got[3] == 4 && got[4] == 3 && got[5] == 4);
    const float one[4] = {1, 1, 1, 1};
    glPatchParameterfv(GL_PATCH_DEFAULT_OUTER_LEVEL, one), glPatchParameterfv(GL_PATCH_DEFAULT_INNER_LEVEL, one);
    CHECK(take_err() == GL_NO_ERROR);
}

void test_tess_draw() {
    glViewport(0, 0, kW, kH);
    const float tri[16] = {-1, -1, 3, -1, -1, 3, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    glEnableVertexAttribArray(0), glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, tri);
    const GLuint full = tess_program(kTessVs, kTessTc, kTessTe, nullptr, kTessFs), def = tess_program(kTessVs, nullptr, kTessTe, nullptr, kTessFs);
    CHECK(prog_int(full, GL_TESS_CONTROL_OUTPUT_VERTICES) == 3 && prog_int(full, GL_TESS_GEN_MODE) == GL_TRIANGLES);
    CHECK(prog_int(full, GL_TESS_GEN_SPACING) == GL_EQUAL && prog_int(full, GL_TESS_GEN_VERTEX_ORDER) == GL_CCW && !prog_int(full, GL_TESS_GEN_POINT_MODE));
    CHECK_ERR(prog_int(def, GL_TESS_CONTROL_OUTPUT_VERTICES), GL_INVALID_OPERATION);
    // Primitives against the levels: n*n triangles of an evenly divided one; level 0 culls the patch
    GLuint q[2];
    glGenQueries(2, q);
    auto prims = [&] {
        GLuint n = 0;
        glEndQuery(GL_PRIMITIVES_GENERATED), glGetQueryObjectuiv(q[0], GL_QUERY_RESULT, &n);
        return n;
    };
    glUseProgram(full);
    const GLint level = glGetUniformLocation(full, "level");
    for (float l : {0.0f, 1.0f, 2.0f, 4.0f}) {
        clear(1, 0, 0, 1);
        glUniform1f(level, l), glBeginQuery(GL_PRIMITIVES_GENERATED, q[0]), glDrawArrays(GL_PATCHES, 0, 5); // two vertices too many
        const GLuint n = prims(), want = l == 0 ? 0 : l == 1 ? 1 : l == 2 ? 6 : 24;
        if (n != want) std::printf("  level %g: %u triangles want %u\n", double(l), n, want);
        CHECK(n == want);
        glFinish();
        CHECK_PX(40, 20, l == 0 ? 0xffff0000u : 0xff00ff00u);
        CHECK_PX(3, 60, l == 0 ? 0xffff0000u : 0xff00ff00u);
    }
    // The layout of the control shader in one of two shader objects, in either order
    const char* half[2] = {TS "out vec4 a[]; void f() { gl_out[gl_InvocationID].gl_Position = gl_in[gl_InvocationID].gl_Position; a[gl_InvocationID] = vec4(gl_InvocationID); }",
        TS "layout(vertices = 3) out; out vec4 a[]; void f(); void main() { f(); barrier(); gl_TessLevelOuter[0] = gl_TessLevelOuter[1] = gl_TessLevelOuter[2] = gl_TessLevelInner[0] = a[0].x + 1.0; }"};
    for (int i = 0; i < 2; ++i) {
        const GLuint p = glCreateProgram();
        glAttachShader(p, shader(GL_VERTEX_SHADER, kTessVs)), glAttachShader(p, shader(GL_TESS_CONTROL_SHADER, half[i])), glAttachShader(p, shader(GL_TESS_CONTROL_SHADER, half[1 - i]));
        glAttachShader(p, shader(GL_TESS_EVALUATION_SHADER, kTessTe)), glAttachShader(p, shader(GL_FRAGMENT_SHADER, kTessFs));
        glBindAttribLocation(p, 0, "pos"), glLinkProgram(p);
        CHECK(prog_int(p, GL_LINK_STATUS) == 1 && prog_int(p, GL_TESS_CONTROL_OUTPUT_VERTICES) == 3);
        clear(1, 0, 0, 1), glUseProgram(p), glDrawArrays(GL_PATCHES, 0, 3), glFinish();
        CHECK_PX(40, 20, 0xff00ff00u);
        glUseProgram(0), glDeleteProgram(p);
    }
    // Default levels without a control shader, immediate mode, display lists
    glUseProgram(def), clear(1, 0, 0, 1);
    const float three[4] = {3, 3, 3, 3};
    glPatchParameterfv(GL_PATCH_DEFAULT_OUTER_LEVEL, three), glPatchParameterfv(GL_PATCH_DEFAULT_INNER_LEVEL, three);
    glBeginQuery(GL_PRIMITIVES_GENERATED, q[0]);
    glBegin(GL_PATCHES);
    for (int i = 0; i < 3; ++i) glVertexAttrib2fv(0, tri + 2 * i);
    glEnd();
    CHECK(prims() == 13);
    glFinish();
    CHECK_PX(40, 20, 0xff00ff00u);
    const GLuint list = glGenLists(1);
    const float one[4] = {1, 1, 1, 1};
    glNewList(list, GL_COMPILE), glPatchParameterfv(GL_PATCH_DEFAULT_OUTER_LEVEL, one), glPatchParameterfv(GL_PATCH_DEFAULT_INNER_LEVEL, one);
    glPatchParameteri(GL_PATCH_VERTICES, 4), glEndList();
    CHECK(get_int(GL_PATCH_VERTICES) == 3);
    glCallList(list), glDeleteLists(list, 1);
    CHECK(get_int(GL_PATCH_VERTICES) == 4);
    glBeginQuery(GL_PRIMITIVES_GENERATED, q[0]), glDrawArrays(GL_PATCHES, 0, 8);
    CHECK(prims() == 2);
    glPatchParameteri(GL_PATCH_VERTICES, 3);
    // Primitive restart: the cut patch does not draw
    const uint32_t idx[9] = {3, 3, 9, 0, 1, 2, 9, 4, 4};
    glEnable(GL_PRIMITIVE_RESTART), glPrimitiveRestartIndex(9), clear(1, 0, 0, 1);
    glBeginQuery(GL_PRIMITIVES_GENERATED, q[0]), glDrawElements(GL_PATCHES, 9, GL_UNSIGNED_INT, idx);
    CHECK(prims() == 1 && get_int(GL_PRIMITIVE_RESTART_FOR_PATCHES_SUPPORTED) == 1);
    glDisable(GL_PRIMITIVE_RESTART), glFinish();
    CHECK_PX(40, 20, 0xff00ff00u);
    // Errors
    CHECK_ERR(glDrawArrays(GL_TRIANGLES, 0, 3), GL_INVALID_OPERATION);
    const GLuint plain = program(V15 "in vec4 pos; void main() { gl_Position = pos; }", V15 "out vec4 o; void main() { o = vec4(1); }", "pos");
    glUseProgram(plain);
    CHECK_ERR(glDrawArrays(GL_PATCHES, 0, 3), GL_INVALID_OPERATION);
    CHECK_ERR(glBegin(GL_PATCHES), GL_INVALID_OPERATION);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    CHECK_ERR(prog_int(plain, GL_TESS_GEN_MODE), GL_INVALID_OPERATION);
    glUseProgram(0);
    CHECK_ERR(glDrawArrays(GL_PATCHES, 0, 3), GL_INVALID_OPERATION);
    const GLuint bad = tess_program(kTessVs, kTessTc, nullptr, nullptr, kTessFs, {}, false), none = tess_program(nullptr, kTessTc, kTessTe, nullptr, kTessFs, {}, false);
    for (GLuint p : {full, def, plain, bad, none}) glDeleteProgram(p);
    glDeleteQueries(2, q);
    CHECK(take_err() == GL_NO_ERROR);
}

// Transform feedback of an evaluation shader and of a geometry shader behind it
void test_tess_capture() {
    const float pts[8] = {1, 10, 2, 20, 3, 30, 4, 40};
    glEnableVertexAttribArray(0), glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, pts);
    GLuint buf, q[2];
    glGenBuffers(1, &buf), glGenQueries(2, q);
    auto run = [&](GLuint p, GLenum mode, GLint verts, GLsizei n, size_t floats, GLuint gen, GLuint written) {
        const std::vector<float> init(floats, -99.0f);
        std::vector<float> got(floats);
        GLuint r[2] = {};
        glBindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER, 0, buf);
        glBufferData(GL_TRANSFORM_FEEDBACK_BUFFER, GLsizeiptr(floats * 4), init.data(), GL_STATIC_DRAW);
        glPatchParameteri(GL_PATCH_VERTICES, verts), glUseProgram(p);
        glBeginQuery(GL_PRIMITIVES_GENERATED, q[0]), glBeginQuery(GL_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN, q[1]);
        glEnable(GL_RASTERIZER_DISCARD), glBeginTransformFeedback(mode), glDrawArrays(GL_PATCHES, 0, n), glEndTransformFeedback(), glDisable(GL_RASTERIZER_DISCARD);
        glEndQuery(GL_PRIMITIVES_GENERATED), glEndQuery(GL_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN);
        for (int i = 0; i < 2; ++i) glGetQueryObjectuiv(q[i], GL_QUERY_RESULT, &r[i]);
        if (r[0] != gen || r[1] != written) std::printf("  generated %u written %u, want %u %u\n", r[0], r[1], gen, written);
        CHECK(r[0] == gen && r[1] == written);
        glGetBufferSubData(GL_TRANSFORM_FEEDBACK_BUFFER, 0, GLsizeiptr(floats * 4), got.data());
        return got;
    };
    // Every input of both stages, per patch outputs, levels, barrier and reads of other invocations' outputs
    const GLuint in = tess_program(V15 "in vec4 pos; out vec2 v; void main() { v = pos.xy; gl_Position = vec4(gl_VertexID); }",
        TS "layout(vertices = 2) out; in vec2 v[]; out float a[]; patch out float sum; patch out vec2 arr[2];\n"
           "void main() { a[gl_InvocationID] = v[gl_InvocationID * 2].y + v[gl_InvocationID * 2 + 1].x + 100.0 * gl_PrimitiveID + 1000.0 * gl_PatchVerticesIn; barrier();\n"
           "  if (gl_InvocationID == 0) { sum = a[0] + a[1]; arr[0] = v[3]; arr[1] = gl_in[2].gl_Position.xy; }\n"
           "  gl_TessLevelOuter[0] = 1.0; gl_TessLevelOuter[1] = 2.0; }",
        TS "layout(isolines, point_mode) in; in float a[]; patch in float sum; patch in vec2 arr[2]; out vec4 r0; out vec4 r1;\n"
           "void main() { r0 = vec4(a[0], a[1], sum, gl_TessCoord.x); r1 = vec4(arr[0], arr[1].x, gl_PatchVerticesIn * 10 + gl_PrimitiveID + gl_TessLevelOuter[1]); }",
        nullptr, V15 "out vec4 o; void main() { o = vec4(1); }", {"r0", "r1"});
    CHECK(prog_int(in, GL_TESS_GEN_MODE) == GL_ISOLINES && prog_int(in, GL_TESS_GEN_POINT_MODE) == 1);
    std::vector<float> f = run(in, GL_POINTS, 4, 4, 32, 3, 3);
    const float want[8] = {4012, 4034, 8046, -1, 4, 40, 2, 22};
    for (int v = 0; v < 3; ++v)
        for (int c = 0; c < 8; ++c)
            if (c != 3) {
                if (f[size_t(v * 8 + c)] != want[c]) std::printf("  vertex %d component %d: %g want %g\n", v, c, double(f[size_t(v * 8 + c)]), double(want[c]));
                CHECK(f[size_t(v * 8 + c)] == want[c]);
            }
    CHECK(f[3] + f[11] + f[19] == 1.5f && f[24] == -99);
    // A geometry shader that turns every triangle into a line; a full buffer stops recording
    const char* gs = V15 "layout(triangles) in; layout(line_strip, max_vertices = 2) out; in vec4 col[]; out float x;\n"
                         "void main() { for (int i = 0; i < 2; ++i) { x = col[i].y + i; gl_Position = vec4(0); EmitVertex(); } }";
    const GLuint behind = tess_program(kTessVs, kTessTc, kTessTe, gs, V15 "out vec4 o; void main() { o = vec4(1); }", {"x"});
    glUseProgram(behind), glUniform1f(glGetUniformLocation(behind, "level"), 2);
    f = run(behind, GL_LINES, 3, 3, 8, 6, 4);
    CHECK(f[0] == 1 && f[1] == 2 && f[6] == 1 && f[7] == 2);
    const GLuint wrong = tess_program(kTessVs, kTessTc, TS "layout(isolines) in; out vec4 col; void main() { col = gl_Position = vec4(0); }", gs, kTessFs, {}, false);
    // The feedback mode must match what the evaluation shader makes
    const GLuint cap = tess_program(kTessVs, nullptr, kTessTe, nullptr, kTessFs, {"col"});
    glUseProgram(cap), glBeginTransformFeedback(GL_LINES);
    CHECK_ERR(glDrawArrays(GL_PATCHES, 0, 3), GL_INVALID_OPERATION);
    glEndTransformFeedback(), glPatchParameteri(GL_PATCH_VERTICES, 3), glUseProgram(0);
    for (GLuint p : {in, behind, wrong, cap}) glDeleteProgram(p);
    glBindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER, 0, 0), glDeleteBuffers(1, &buf), glDeleteQueries(2, q);
    CHECK(take_err() == GL_NO_ERROR);
}

// Uniforms, blocks, textures, storage buffers, counters and images of both stages, with their queries
void test_tess_resources() {
    const float tri[6] = {-1, -1, 3, -1, -1, 3};
    glEnableVertexAttribArray(0), glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, tri);
    const GLuint p = tess_program(kTessVs,
        TS SSBO COUNTERS "layout(vertices = 3) out; uniform vec4 cu; layout(std140) uniform CB { vec4 cb; }; uniform sampler2D ct; patch out vec4 pc;\n"
        "layout(std430) buffer CS { uint cn[4]; }; layout(binding = 1) uniform atomic_uint cc;\n"
        "void main() { gl_out[gl_InvocationID].gl_Position = gl_in[gl_InvocationID].gl_Position; cn[gl_InvocationID] = 7u + uint(gl_InvocationID); atomicCounterIncrement(cc);\n"
        "  pc = cu + cb + texture(ct, vec2(0.5)); gl_TessLevelOuter[0] = gl_TessLevelOuter[1] = gl_TessLevelOuter[2] = gl_TessLevelInner[0] = 1.0; }",
        TS SSBO "layout(triangles, cw) in; uniform vec4 eu; layout(std140) uniform EB { vec4 eb; }; uniform sampler2D et; patch in vec4 pc; out vec4 col;\n"
        "buffer ES { uint hits; };\n"
        "void main() { gl_Position = gl_TessCoord.x * gl_in[0].gl_Position + gl_TessCoord.y * gl_in[1].gl_Position + gl_TessCoord.z * gl_in[2].gl_Position;\n"
        "  atomicAdd(hits, 1u); col = pc + eu + eb + textureLod(et, vec2(0.5), 0.0); }", nullptr, kTessFs);
    CHECK(prog_int(p, GL_TESS_GEN_VERTEX_ORDER) == GL_CW);
    GLuint tex[2], ubo[2];
    glGenTextures(2, tex), glGenBuffers(2, ubo);
    const uint8_t px[2][4] = {{0, 0, 51, 0}, {0, 0, 0, 102}};
    const float blk[2][4] = {{0, 0.2f, 0, 0}, {0, 0.2f, 0, 0.6f}};
    for (GLuint i = 0; i < 2; ++i) {
        glActiveTexture(GL_TEXTURE0 + 60 + i), glBindTexture(GL_TEXTURE_2D, tex[i]), glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, px[i]);
        glBindBufferBase(GL_UNIFORM_BUFFER, 50 + i, ubo[i]), glBufferData(GL_UNIFORM_BUFFER, 16, blk[i], GL_STATIC_DRAW);
        glUniformBlockBinding(p, glGetUniformBlockIndex(p, i ? "EB" : "CB"), 50 + i);
    }
    DataBuffer cs(GL_SHADER_STORAGE_BUFFER, {0, 0, 0, 0}), es(GL_SHADER_STORAGE_BUFFER, {0}), cc(GL_ATOMIC_COUNTER_BUFFER, {5});
    const GLuint ci = glGetProgramResourceIndex(p, GL_SHADER_STORAGE_BLOCK, "CS"), ei = glGetProgramResourceIndex(p, GL_SHADER_STORAGE_BLOCK, "ES");
    glShaderStorageBlockBinding(p, ci, 2), glShaderStorageBlockBinding(p, ei, 3);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, cs.id), glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 3, es.id), glBindBufferBase(GL_ATOMIC_COUNTER_BUFFER, 1, cc.id);
    glUseProgram(p);
    glUniform4f(glGetUniformLocation(p, "cu"), 0.4f, 0, 0, 0), glUniform4f(glGetUniformLocation(p, "eu"), 0.2f, 0, 0.4f, 0);
    glUniform1i(glGetUniformLocation(p, "ct"), 60), glUniform1i(glGetUniformLocation(p, "et"), 61);
    clear(0, 0, 0, 0), glDrawArrays(GL_PATCHES, 0, 3), glFinish();
    CHECK_PX(40, 20, 0xff996699u);
    CHECK(cs.get() == (std::vector<uint32_t>{7, 8, 9, 0}));
    CHECK(es.get()[0] >= 3);
    CHECK(cc.get()[0] == 8);
    // References
    const GLuint cu = glGetProgramResourceIndex(p, GL_UNIFORM, "cu"), eb = glGetProgramResourceIndex(p, GL_UNIFORM_BLOCK, "EB");
    CHECK(resource_prop(p, GL_UNIFORM, cu, GL_REFERENCED_BY_TESS_CONTROL_SHADER) == 1 && resource_prop(p, GL_UNIFORM, cu, GL_REFERENCED_BY_TESS_EVALUATION_SHADER) == 0);
    CHECK(resource_prop(p, GL_UNIFORM_BLOCK, eb, GL_REFERENCED_BY_TESS_CONTROL_SHADER) == 0 && resource_prop(p, GL_UNIFORM_BLOCK, eb, GL_REFERENCED_BY_TESS_EVALUATION_SHADER) == 1);
    CHECK(resource_prop(p, GL_SHADER_STORAGE_BLOCK, ci, GL_REFERENCED_BY_TESS_CONTROL_SHADER) == 1 && resource_prop(p, GL_SHADER_STORAGE_BLOCK, ci, GL_REFERENCED_BY_VERTEX_SHADER) == 0);
    GLint v = -1;
    glGetActiveUniformBlockiv(p, eb, GL_UNIFORM_BLOCK_REFERENCED_BY_TESS_EVALUATION_SHADER, &v); CHECK(v == 1);
    glGetActiveUniformBlockiv(p, eb, GL_UNIFORM_BLOCK_REFERENCED_BY_TESS_CONTROL_SHADER, &v); CHECK(v == 0);
    glGetActiveAtomicCounterBufferiv(p, 0, GL_ATOMIC_COUNTER_BUFFER_REFERENCED_BY_TESS_CONTROL_SHADER, &v); CHECK(v == 1);
    glGetActiveAtomicCounterBufferiv(p, 0, GL_ATOMIC_COUNTER_BUFFER_REFERENCED_BY_TESS_EVALUATION_SHADER, &v); CHECK(v == 0);
    CHECK(take_err() == GL_NO_ERROR);
    glUseProgram(0), glDeleteProgram(p), glDeleteTextures(2, tex), glDeleteBuffers(2, ubo), glActiveTexture(GL_TEXTURE0);
}

// Programs of single stages in a pipeline object
void test_tess_separate() {
#define PV "out gl_PerVertex { vec4 gl_Position; };\n"
#define PI "in gl_PerVertex { vec4 gl_Position; } gl_in[gl_MaxPatchVertices];\n"
    const float tri[6] = {-1, -1, 3, -1, -1, 3};
    glEnableVertexAttribArray(0), glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, tri);
    const char* src[4] = {
        "#version 150\n#extension GL_ARB_separate_shader_objects : require\n#extension GL_ARB_explicit_attrib_location : require\n" PV "layout(location = 0) in vec4 pos; void main() { gl_Position = pos; }",
        TS "#extension GL_ARB_separate_shader_objects : require\nlayout(vertices = 3) out;\n" PI "out gl_PerVertex { vec4 gl_Position; } gl_out[];\nlayout(location = 0) patch out vec4 tint; uniform vec4 c;\n"
           "void main() { gl_out[gl_InvocationID].gl_Position = gl_in[gl_InvocationID].gl_Position; tint = c; gl_TessLevelOuter[0] = gl_TessLevelOuter[1] = gl_TessLevelOuter[2] = gl_TessLevelInner[0] = 2.0; }",
        TS "#extension GL_ARB_separate_shader_objects : require\nlayout(triangles) in;\n" PI PV "layout(location = 0) patch in vec4 tint; layout(location = 2) out vec4 col;\n"
           "void main() { gl_Position = gl_TessCoord.x * gl_in[0].gl_Position + gl_TessCoord.y * gl_in[1].gl_Position + gl_TessCoord.z * gl_in[2].gl_Position; col = tint; }",
        "#version 150\n#extension GL_ARB_separate_shader_objects : require\nlayout(location = 2) in vec4 col; out vec4 o; void main() { o = col; }"};
    const GLenum type[4] = {GL_VERTEX_SHADER, GL_TESS_CONTROL_SHADER, GL_TESS_EVALUATION_SHADER, GL_FRAGMENT_SHADER};
    const GLbitfield bit[4] = {GL_VERTEX_SHADER_BIT, GL_TESS_CONTROL_SHADER_BIT, GL_TESS_EVALUATION_SHADER_BIT, GL_FRAGMENT_SHADER_BIT};
    GLuint prog[4], pl = 0;
    glGenProgramPipelines(1, &pl);
    for (int i = 0; i < 4; ++i) {
        prog[i] = glCreateShaderProgramv(type[i], 1, &src[i]);
        if (!prog_int(prog[i], GL_LINK_STATUS)) {
            char log[512];
            glGetProgramInfoLog(prog[i], sizeof(log), nullptr, log), std::printf("  stage %d: %s\n", i, log);
        }
        CHECK(prog_int(prog[i], GL_LINK_STATUS) == 1);
        glUseProgramStages(pl, bit[i], prog[i]);
        GLint v = 0;
        glGetProgramPipelineiv(pl, type[i], &v);
        CHECK(GLuint(v) == prog[i]);
    }
    glProgramUniform4f(prog[1], glGetUniformLocation(prog[1], "c"), 0, 0, 1, 1);
    const GLuint ti = glGetProgramResourceIndex(prog[1], GL_PROGRAM_OUTPUT, "tint"), ii = glGetProgramResourceIndex(prog[2], GL_PROGRAM_INPUT, "tint");
    CHECK(resource_prop(prog[1], GL_PROGRAM_OUTPUT, ti, GL_IS_PER_PATCH) == 1 && resource_prop(prog[2], GL_PROGRAM_INPUT, ii, GL_IS_PER_PATCH) == 1);
    CHECK(resource_prop(prog[2], GL_PROGRAM_INPUT, ii, GL_REFERENCED_BY_TESS_EVALUATION_SHADER) == 1);
    glUseProgram(0), glBindProgramPipeline(pl);
    clear(1, 0, 0, 1), glDrawArrays(GL_PATCHES, 0, 3), glFinish();
    CHECK_PX(40, 20, 0xff0000ffu);
    glProgramUniform4f(prog[1], glGetUniformLocation(prog[1], "c"), 0, 1, 1, 1);
    glDrawArrays(GL_PATCHES, 0, 3), glFinish();
    CHECK_PX(40, 20, 0xff00ffffu);
    glUseProgramStages(pl, GL_TESS_CONTROL_SHADER_BIT, 0);
    glUseProgramStages(pl, GL_TESS_EVALUATION_SHADER_BIT, 0);
    CHECK_ERR(glDrawArrays(GL_PATCHES, 0, 3), GL_INVALID_OPERATION);
    glUseProgramStages(pl, GL_TESS_CONTROL_SHADER_BIT, prog[1]);
    CHECK_ERR(glDrawArrays(GL_PATCHES, 0, 3), GL_INVALID_OPERATION);
    CHECK_ERR(glDrawArrays(GL_TRIANGLES, 0, 3), GL_INVALID_OPERATION);
    glBindProgramPipeline(0), glUseProgram(prog[1]);
    CHECK_ERR(glDrawArrays(GL_TRIANGLES, 0, 3), GL_INVALID_OPERATION);
    glUseProgram(0), glDeleteProgramPipelines(1, &pl);
    for (GLuint p : prog) glDeleteProgram(p);
    CHECK(take_err() == GL_NO_ERROR);
}

void test_tessellation() {
    HwScope hw;
    test_tess_state();
    test_tess_draw();
    test_tess_capture();
    test_tess_resources();
    test_tess_separate();
    glDisableVertexAttribArray(0);
    state_changed(kSgAll);
}
