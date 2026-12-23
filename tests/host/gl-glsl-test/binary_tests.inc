// Program binaries: equal for equal programs, and altered ones with a valid checksum do no harm. Included by
// gl_glsl_test.cc inside its namespace
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

constexpr const char* kBinVs = "#version 150\n#extension GL_ARB_gpu_shader_fp64 : require\n#extension GL_ARB_shader_subroutine : require\n"
    "in vec4 pos; in vec3 n[2]; uniform dmat3 dm; uniform vec4 off[3]; uniform mat2x3 m; flat out dvec3 d; out vec2 t; out gl_PerVertex { vec4 gl_Position; float gl_PointSize; };\n"
    "subroutine vec4 P(vec4 p); subroutine(P) vec4 keep(vec4 p) { return p; } subroutine(P) vec4 away(vec4 p) { return p + off[gl_VertexID % 3]; }\n"
    "subroutine uniform P place[2];\n"
    "void main() { gl_Position = place[0](pos) + place[1](vec4(n[1] * 0.01, 0)); gl_PointSize = 2; d = dm * dvec3(n[0]); t = m[1].xy; }";
constexpr const char* kBinFs = "#version 150\n#extension GL_ARB_gpu_shader_fp64 : require\n#extension GL_ARB_shader_storage_buffer_object : require\n"
    "#extension GL_ARB_shader_atomic_counters : require\n#extension GL_ARB_shader_image_load_store : require\n#extension GL_ARB_explicit_uniform_location : require\n"
    "flat in dvec3 d; in vec2 t; uniform sampler2D tex[2]; uniform sampler2DShadow shadow; layout(location = 20) uniform int pick; layout(rgba8) uniform image2D img;\n"
    "layout(std140) uniform U { vec4 a; dvec3 b; } u[2]; layout(std430, binding = 3) buffer S { uint n; double x[]; } s; layout(binding = 1) uniform atomic_uint hits;\n"
    "out vec4 c; out ivec4 c1;\n"
    "void main() { s.n += uint(s.x.length()); atomicCounterIncrement(hits); imageStore(img, ivec2(0), vec4(d, 1)); c1 = ivec4(pick);\n"
    "  c = texture(tex[0], t) + textureOffset(tex[1], t, ivec2(1)) + texture(shadow, vec3(t, 0.5)) + u[0].a + u[1].a + vec4(u[1].b + d, 1); }";
constexpr const char* kBinOldVs = "#version 120\nvarying vec4 col; uniform vec4 tint = vec4(0.5);\n"
    "void main() { gl_Position = gl_ModelViewProjectionMatrix * gl_Vertex; col = gl_LightSource[1].diffuse * tint + gl_Color + gl_TextureMatrix[2][1]; gl_TexCoord[1] = gl_MultiTexCoord1; gl_ClipVertex = gl_Vertex; }";
constexpr const char* kBinOldFs = "#version 120\nvarying vec4 col; uniform sampler2D a; uniform samplerCube b;\n"
    "void main() { gl_FragColor = col + texture2D(a, gl_TexCoord[1].xy) + textureCube(b, vec3(1)) + gl_Fog.color; }";

std::vector<uint8_t> program_bytes(GLuint p, GLenum& fmt) {
    std::vector<uint8_t> bin(size_t(prog_int(p, GL_PROGRAM_BINARY_LENGTH)));
    glGetProgramBinary(p, GLsizei(bin.size()), nullptr, &fmt, bin.data());
    return bin;
}

// Asks everything there is to ask about a program and draws with it
void exercise(GLuint p) {
    constexpr GLenum kLists[] = {GL_UNIFORM, GL_UNIFORM_BLOCK, GL_PROGRAM_INPUT, GL_PROGRAM_OUTPUT, GL_BUFFER_VARIABLE, GL_SHADER_STORAGE_BLOCK, GL_ATOMIC_COUNTER_BUFFER,
                                 GL_TRANSFORM_FEEDBACK_VARYING, GL_TRANSFORM_FEEDBACK_BUFFER, GL_VERTEX_SUBROUTINE, GL_VERTEX_SUBROUTINE_UNIFORM};
    constexpr GLenum kProps[] = {GL_NAME_LENGTH, GL_TYPE, GL_ARRAY_SIZE, GL_OFFSET, GL_BLOCK_INDEX, GL_LOCATION, GL_BUFFER_BINDING, GL_NUM_ACTIVE_VARIABLES,
                                 GL_REFERENCED_BY_VERTEX_SHADER, GL_TRANSFORM_FEEDBACK_BUFFER_INDEX, GL_ATOMIC_COUNTER_BUFFER_INDEX, GL_NUM_COMPATIBLE_SUBROUTINES};
    for (GLenum l : kLists) {
        GLint n = 0;
        glGetProgramInterfaceiv(p, l, GL_ACTIVE_RESOURCES, &n);
        for (GLint i = 0; i < n && i < 40; ++i) {
            char nm[64] = "";
            if (l != GL_ATOMIC_COUNTER_BUFFER && l != GL_TRANSFORM_FEEDBACK_BUFFER) glGetProgramResourceName(p, l, GLuint(i), sizeof(nm), nullptr, nm), glGetProgramResourceIndex(p, l, nm);
            if (l == GL_UNIFORM || l == GL_PROGRAM_INPUT) glGetProgramResourceLocation(p, l, nm);
            GLint v[40];
            for (GLenum k : kProps) glGetProgramResourceiv(p, l, GLuint(i), 1, &k, 40, nullptr, v);
        }
    }
    glUseProgram(p);
    const GLfloat f[16] = {1, 0, 0, 0, 0, 1};
    const GLdouble d[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9};
    for (GLint l = 0; l < 24; ++l) {
        GLdouble v[16];
        glGetUniformdv(p, l, v);
        glUniform1i(l, l & 3), glUniform4fv(l, 1, f), glUniformMatrix2x3fv(l, 1, GL_FALSE, f), glUniformMatrix3dv(l, 1, GL_FALSE, d);
    }
    GLint subs = 0;
    glGetProgramStageiv(p, GL_VERTEX_SHADER, GL_ACTIVE_SUBROUTINE_UNIFORM_LOCATIONS, &subs);
    const std::vector<GLuint> sel(size_t(subs), 0u);
    if (subs) glUniformSubroutinesuiv(GL_VERTEX_SHADER, subs, sel.data());
    glBeginTransformFeedback(GL_POINTS), glDrawArrays(GL_POINTS, 0, 3), glEndTransformFeedback();
    glUseProgram(0);
    while (glGetError() != GL_NO_ERROR) {}
}

void test_program_binaries() {
    HwScope hw;
    if (!listed_ext("GL_ARB_gpu_shader_fp64") || !listed_ext("GL_ARB_shader_image_load_store")) return;
    struct { const char *vs, *fs; std::initializer_list<const char*> names; } kPrograms[] = {{kBinVs, kBinFs, {"d", "gl_Position"}}, {kBinOldVs, kBinOldFs, {"col"}}};
    DataBuffer rec(GL_TRANSFORM_FEEDBACK_BUFFER, std::vector<uint32_t>(256)), sto(GL_SHADER_STORAGE_BUFFER, std::vector<uint32_t>(64)), cnt(GL_ATOMIC_COUNTER_BUFFER, std::vector<uint32_t>(64)),
        ubo(GL_UNIFORM_BUFFER, std::vector<uint32_t>(64));
    glBindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER, 0, rec.id), glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 3, sto.id), glBindBufferBase(GL_ATOMIC_COUNTER_BUFFER, 1, cnt.id), glBindBufferBase(GL_UNIFORM_BUFFER, 0, ubo.id);
    uint32_t seed = 99, loaded = 0;
    auto rnd = [&](size_t n) { return seed = seed * 1664525u + 1013904223u, size_t(uint64_t{seed >> 1} * n >> 31); };
    for (const auto& k : kPrograms) {
        GLenum fmt = 0;
        std::vector<uint8_t> bin[2];
        for (int i = 0; i < 2; ++i) {
            mallopt(M_PERTURB, i ? 0xc3 : 0x5a); // fresh heap memory has other bytes
            const GLuint p = xfb_program(k.vs, k.fs, k.names, GL_INTERLEAVED_ATTRIBS);
            bin[i] = program_bytes(p, fmt), exercise(p), glDeleteProgram(p);
        }
        CHECK(!bin[0].empty() && bin[0] == bin[1]);
        const GLuint p = glCreateProgram();
        glProgramBinary(p, fmt, bin[0].data(), GLsizei(bin[0].size()));
        CHECK(prog_int(p, GL_LINK_STATUS) && program_bytes(p, fmt) == bin[0] && take_err() == GL_NO_ERROR);
        const auto refused = g_pipe_errors; // the server refuses some of what altered programs ask for
        for (int i = 0; i < 1500; ++i) {
            std::vector<uint8_t> bad(bin[0]);
            const size_t tables = bad.size() / 3, at = 17 + (i & 3 ? bad.size() - 17 - tables + rnd(tables) : rnd(bad.size() - 17)); // the modules come first
            constexpr uint32_t kWords[] = {0, 1, 2, 5, 16, 31, 32, 33, 60, 255, 65535, 0x80000000u, 0xfffffffeu, 0xffffffffu};
            if (i & 1 && at + 4 <= bad.size()) std::memcpy(&bad[at], &kWords[rnd(14)], 4);
            else bad[at] = uint8_t(rnd(256));
            if (i % 50 == 0) bad.resize(at);
            uint32_t h[4], sum = 0x811c9dc5u; // after the byte with the stages: magic, version, bytes, checksum
            for (size_t b = 17; b < bad.size(); ++b) sum = (sum ^ bad[b]) * 0x01000193u;
            std::memcpy(h, &bad[1], 16), h[2] = uint32_t(bad.size() - 1), h[3] = sum, std::memcpy(&bad[1], h, 16);
            glProgramBinary(p, fmt, bad.data(), GLsizei(bad.size()));
            if (prog_int(p, GL_LINK_STATUS)) ++loaded, exercise(p);
            while (glGetError() != GL_NO_ERROR) {}
        }
        glFinish(), g_pipe_errors = refused;
        glDeleteProgram(p);
    }
    mallopt(M_PERTURB, 0);
    CHECK(loaded > 300);
    std::printf("program binaries: %u altered ones load\n", loaded);
    glBindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER, 0, 0), glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 3, 0), glBindBufferBase(GL_ATOMIC_COUNTER_BUFFER, 1, 0), glBindBufferBase(GL_UNIFORM_BUFFER, 0, 0);
    clear(0, 0, 0, 0), glFinish();
    CHECK(take_err() == GL_NO_ERROR);
}
