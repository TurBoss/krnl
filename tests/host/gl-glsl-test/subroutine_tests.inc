// GL_ARB_shader_subroutine: included by gl_glsl_test.cc inside its namespace
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#define SR "#version 150\n#extension GL_ARB_shader_subroutine : require\n#extension GL_ARB_explicit_uniform_location : require\n#extension GL_ARB_separate_shader_objects : require\n"

constexpr const char* kSubVs = SR "in vec4 pos;\nsubroutine vec4 P(vec4 p); subroutine(P) vec4 keep(vec4 p) { return p; } subroutine(P) vec4 away(vec4 p) { return p + vec4(5, 0, 0, 0); }\n"
                                  "subroutine uniform P place; out gl_PerVertex { vec4 gl_Position; }; void main() { gl_Position = place(pos); }";
constexpr const char* kSubFs = SR "subroutine vec4 C(); subroutine vec4 M(vec4 a, float b);\n"
                                  "subroutine(C) vec4 red() { return vec4(1, 0, 0, 1); }\nsubroutine(C) vec4 green() { return vec4(0, 1, 0, 1); }\n"
                                  "layout(index = 5) subroutine(C) vec4 blue() { return vec4(0, 0, 1, 1); }\n"
                                  "subroutine(M) vec4 plain(vec4 a, float b) { return a; }\nsubroutine(M) vec4 half_(vec4 a, float b) { return a * b; }\n"
                                  "subroutine uniform C col[2]; layout(location = 4) subroutine uniform M mod; uniform int pick; out vec4 o;\n"
                                  "void main() { o = mod(col[pick](), 0.0); }";

GLint stage_int(GLuint p, GLenum stage, GLenum e) {
    GLint v = -77;
    glGetProgramStageiv(p, stage, e, &v);
    return v;
}
GLuint selected(GLenum stage, GLint loc) {
    GLuint v = 77;
    glGetUniformSubroutineuiv(stage, loc, &v);
    return v;
}
uint32_t sub_px() {
    clear(0, 0, 0, 0), glDrawArrays(GL_TRIANGLES, 0, 3), glFinish();
    return pixel(20, 20);
}

void test_subroutine_queries() {
    CHECK(listed_ext("GL_ARB_shader_subroutine") && get_int(GL_MAX_SUBROUTINES) >= 256 && get_int(GL_MAX_SUBROUTINE_UNIFORM_LOCATIONS) >= 1024);
    const GLuint p = program(kSubVs, kSubFs, "pos");
    constexpr GLenum F = GL_FRAGMENT_SHADER, V = GL_VERTEX_SHADER;
    CHECK(stage_int(p, V, GL_ACTIVE_SUBROUTINES) == 2 && stage_int(p, V, GL_ACTIVE_SUBROUTINE_UNIFORMS) == 1 && stage_int(p, V, GL_ACTIVE_SUBROUTINE_UNIFORM_LOCATIONS) == 1);
    CHECK(stage_int(p, F, GL_ACTIVE_SUBROUTINES) == 6 && stage_int(p, F, GL_ACTIVE_SUBROUTINE_UNIFORMS) == 2 && stage_int(p, F, GL_ACTIVE_SUBROUTINE_UNIFORM_LOCATIONS) == 5);
    CHECK(stage_int(p, F, GL_ACTIVE_SUBROUTINE_MAX_LENGTH) == 6 && stage_int(p, F, GL_ACTIVE_SUBROUTINE_UNIFORM_MAX_LENGTH) == 7);
    CHECK(stage_int(p, GL_GEOMETRY_SHADER, GL_ACTIVE_SUBROUTINES) == 0 && stage_int(p, GL_GEOMETRY_SHADER, GL_ACTIVE_SUBROUTINE_UNIFORM_LOCATIONS) == 0);
    CHECK(glGetSubroutineUniformLocation(p, F, "mod") == 4 && glGetSubroutineUniformLocation(p, F, "col") == 0 && glGetSubroutineUniformLocation(p, F, "col[1]") == 1);
    CHECK(glGetSubroutineUniformLocation(p, F, "place") == -1 && glGetSubroutineUniformLocation(p, V, "place") == 0 && glGetSubroutineUniformLocation(p, F, "col[2]") == -1);
    CHECK(glGetSubroutineIndex(p, F, "blue") == 5 && glGetSubroutineIndex(p, F, "red") == 0 && glGetSubroutineIndex(p, F, "keep") == GL_INVALID_INDEX);
    CHECK(glGetSubroutineIndex(p, V, "away") == 1 && glGetUniformLocation(p, "mod") == -1);
    CHECK(prog_int(p, GL_ACTIVE_UNIFORMS) == 1); // pick
    const GLuint at = glGetProgramResourceIndex(p, GL_FRAGMENT_SUBROUTINE_UNIFORM, "col");
    GLint v[8] = {};
    glGetActiveSubroutineUniformiv(p, F, at, GL_NUM_COMPATIBLE_SUBROUTINES, v), glGetActiveSubroutineUniformiv(p, F, at, GL_COMPATIBLE_SUBROUTINES, v + 1);
    CHECK(v[0] == 3 && v[1] == 0 && v[2] == 1 && v[3] == 5 && !v[4]);
    glGetActiveSubroutineUniformiv(p, F, at, GL_UNIFORM_SIZE, v), glGetActiveSubroutineUniformiv(p, F, at, GL_UNIFORM_NAME_LENGTH, v + 1);
    CHECK(v[0] == 2 && v[1] == 7);
    char name[16];
    GLsizei n = 0;
    glGetActiveSubroutineUniformName(p, F, at, 16, &n, name);
    CHECK(n == 6 && !std::strcmp(name, "col[0]"));
    glGetActiveSubroutineName(p, F, 5, 3, &n, name);
    CHECK(n == 2 && !std::strcmp(name, "bl"));
    const GLenum props[] = {GL_LOCATION, GL_ARRAY_SIZE, GL_COMPATIBLE_SUBROUTINES, GL_NUM_COMPATIBLE_SUBROUTINES};
    glGetProgramResourceiv(p, GL_FRAGMENT_SUBROUTINE_UNIFORM, at ^ 1u, 4, props, 8, &n, v);
    CHECK(n == 5 && v[0] == 4 && v[1] == 1 && v[2] == static_cast<GLint>(glGetSubroutineIndex(p, F, "plain")) && v[3] == static_cast<GLint>(glGetSubroutineIndex(p, F, "half_")) && v[4] == 2);
    glGetProgramInterfaceiv(p, GL_FRAGMENT_SUBROUTINE_UNIFORM, GL_MAX_NUM_COMPATIBLE_SUBROUTINES, v);
    CHECK(v[0] == 3 && take_err() == GL_NO_ERROR);
    CHECK_ERR(glGetActiveSubroutineUniformiv(p, F, 2, GL_UNIFORM_SIZE, v), GL_INVALID_VALUE);
    CHECK_ERR(glGetActiveSubroutineUniformiv(p, F, 0, GL_UNIFORM_TYPE, v), GL_INVALID_ENUM);
    CHECK_ERR(glGetActiveSubroutineName(p, F, 6, 16, &n, name), GL_INVALID_VALUE);
    CHECK_ERR(glGetActiveSubroutineName(p, GL_TEXTURE_2D, 0, 16, &n, name), GL_INVALID_ENUM);
    CHECK_ERR(stage_int(p, GL_TEXTURE_2D, GL_ACTIVE_SUBROUTINES), GL_INVALID_ENUM);
    CHECK_ERR(stage_int(p, F, GL_LINK_STATUS), GL_INVALID_ENUM);
    CHECK_ERR(glGetProgramResourceiv(p, GL_FRAGMENT_SUBROUTINE, 0, 1, props, 8, &n, v), GL_INVALID_OPERATION);
    CHECK_ERR(glGetSubroutineUniformLocation(p + 1000, F, "mod"), GL_INVALID_VALUE);
    const GLuint none = glCreateProgram();
    CHECK(stage_int(none, F, GL_ACTIVE_SUBROUTINES) == 0 && stage_int(none, F, GL_ACTIVE_SUBROUTINE_UNIFORM_LOCATIONS) == 0);
    CHECK_ERR(glGetSubroutineUniformLocation(none, F, "mod"), GL_INVALID_OPERATION);
    glDeleteProgram(none), glDeleteProgram(p);
    CHECK(take_err() == GL_NO_ERROR);
}

void test_subroutine_draw() {
    glViewport(0, 0, kW, kH);
    const float tri[6] = {-1, -1, 3, -1, -1, 3};
    glEnableVertexAttribArray(0), glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, tri);
    const GLuint p = program(kSubVs, kSubFs, "pos");
    constexpr GLenum F = GL_FRAGMENT_SHADER, V = GL_VERTEX_SHADER;
    const GLuint plain = glGetSubroutineIndex(p, F, "plain"), half = glGetSubroutineIndex(p, F, "half_");
    glUseProgram(0);
    CHECK_ERR(glUniformSubroutinesuiv(F, 0, nullptr), GL_INVALID_OPERATION);
    glUseProgram(p);
    CHECK(sub_px() == 0xffff0000u && selected(F, 0) == 0 && selected(F, 4) == plain); // the first function of each
    const GLuint sel[5] = {5, 1, 99, 99, plain}; // unused locations do not matter
    glUniformSubroutinesuiv(F, 5, sel);
    CHECK(take_err() == GL_NO_ERROR && sub_px() == 0xff0000ffu && selected(F, 0) == 5 && selected(F, 1) == 1);
    glUniform1i(glGetUniformLocation(p, "pick"), 1);
    CHECK(sub_px() == 0xff00ff00u);
    // Errors change nothing
    const GLuint far[5] = {0, 6, 0, 0, plain}, unfit[5] = {0, half, 0, 0, plain}, gap[5] = {0, 4, 0, 0, plain};
    CHECK_ERR(glUniformSubroutinesuiv(F, 4, sel), GL_INVALID_VALUE);
    CHECK_ERR(glUniformSubroutinesuiv(F, 6, sel), GL_INVALID_VALUE);
    CHECK_ERR(glUniformSubroutinesuiv(F, 5, far), GL_INVALID_VALUE);
    CHECK_ERR(glUniformSubroutinesuiv(F, 5, unfit), GL_INVALID_OPERATION);
    CHECK_ERR(glUniformSubroutinesuiv(F, 5, gap), GL_INVALID_OPERATION);
    CHECK_ERR(glUniformSubroutinesuiv(GL_GEOMETRY_SHADER, 0, sel), GL_INVALID_OPERATION);
    CHECK_ERR(glUniformSubroutinesuiv(GL_TEXTURE_2D, 5, sel), GL_INVALID_ENUM);
    CHECK_ERR(selected(F, 5), GL_INVALID_VALUE);
    CHECK(selected(F, 0) == 5 && sub_px() == 0xff00ff00u);
    const GLuint dark[5] = {5, 1, 0, 0, half};
    glUniformSubroutinesuiv(F, 5, dark);
    CHECK(sub_px() == 0x00000000u);
    // The vertex stage on its own; a display list selects
    const GLuint one = 1, zero = 0, list = glGenLists(1);
    glUniformSubroutinesuiv(F, 5, sel), glUniformSubroutinesuiv(V, 1, &one);
    CHECK(sub_px() == 0);
    if (list) {
        GLuint from = 0;
        glNewList(list, GL_COMPILE), glUniformSubroutinesuiv(V, 1, &from), glEndList();
        from = 1;
        CHECK(selected(V, 0) == 1);
        glCallList(list);
        CHECK(selected(V, 0) == 0 && sub_px() == 0xff00ff00u);
        glDeleteLists(list, 1);
    } else {
        take_err(), glUniformSubroutinesuiv(V, 1, &zero);
    }
    // Using a program again and linking it select the first functions, its uniforms stay with the former
    glUseProgram(p);
    CHECK(selected(F, 0) == 0 && selected(F, 1) == 0 && sub_px() == 0xffff0000u);
    glUniformSubroutinesuiv(F, 5, sel), glLinkProgram(p);
    CHECK(selected(F, 0) == 0 && sub_px() == 0xffff0000u);
    // A binary keeps the functions
    GLint len = prog_int(p, GL_PROGRAM_BINARY_LENGTH);
    std::vector<uint8_t> bin(static_cast<size_t>(len));
    GLenum fmt = 0;
    glGetProgramBinary(p, len, nullptr, &fmt, bin.data());
    const GLuint q = glCreateProgram();
    glProgramBinary(q, fmt, bin.data(), len);
    CHECK(prog_int(q, GL_LINK_STATUS) == 1 && glGetSubroutineIndex(q, F, "blue") == 5 && glGetSubroutineUniformLocation(q, F, "mod") == 4);
    glUseProgram(q), glUniformSubroutinesuiv(F, 5, sel);
    CHECK(sub_px() == 0xff0000ffu);
    glUseProgram(0), glDeleteProgram(p), glDeleteProgram(q);
    CHECK(take_err() == GL_NO_ERROR);
}

// Stages of a pipeline object have their own selections, which last until the program of the stage changes
void test_subroutine_pipeline() {
    glViewport(0, 0, kW, kH);
    const float tri[6] = {-1, -1, 3, -1, -1, 3};
    const GLuint v = glCreateShaderProgramv(GL_VERTEX_SHADER, 1, &kSubVs), f = glCreateShaderProgramv(GL_FRAGMENT_SHADER, 1, &kSubFs);
    CHECK(prog_int(v, GL_LINK_STATUS) == 1 && prog_int(f, GL_LINK_STATUS) == 1);
    const GLuint loc = static_cast<GLuint>(glGetAttribLocation(v, "pos"));
    glEnableVertexAttribArray(loc), glVertexAttribPointer(loc, 2, GL_FLOAT, GL_FALSE, 0, tri);
    GLuint pp[2];
    glGenProgramPipelines(2, pp);
    glUseProgramStages(pp[0], GL_VERTEX_SHADER_BIT, v), glUseProgramStages(pp[0], GL_FRAGMENT_SHADER_BIT, f), glUseProgramStages(pp[1], GL_VERTEX_SHADER_BIT, v);
    glUseProgram(0), glBindProgramPipeline(pp[0]);
    CHECK(sub_px() == 0xffff0000u);
    const GLuint sel[5] = {5, 1, 0, 0, glGetSubroutineIndex(f, GL_FRAGMENT_SHADER, "plain")}, one = 1, zero = 0;
    glUniformSubroutinesuiv(GL_FRAGMENT_SHADER, 5, sel);
    CHECK(take_err() == GL_NO_ERROR && sub_px() == 0xff0000ffu);
    glUniformSubroutinesuiv(GL_VERTEX_SHADER, 1, &one);
    CHECK(sub_px() == 0);
    glUniformSubroutinesuiv(GL_VERTEX_SHADER, 1, &zero);
    CHECK(sub_px() == 0xff0000ffu);
    glUniformSubroutinesuiv(GL_VERTEX_SHADER, 1, &one);
    glUseProgramStages(pp[0], GL_VERTEX_SHADER_BIT, v); // resets the vertex stage alone
    CHECK(selected(GL_VERTEX_SHADER, 0) == 0 && selected(GL_FRAGMENT_SHADER, 0) == 5 && sub_px() == 0xff0000ffu);
    glBindProgramPipeline(pp[1]);
    CHECK_ERR(glUniformSubroutinesuiv(GL_FRAGMENT_SHADER, 5, sel), GL_INVALID_OPERATION);
    glBindProgramPipeline(pp[0]);
    CHECK(sub_px() == 0xffff0000u);
    glBindProgramPipeline(0), glDeleteProgramPipelines(2, pp), glDeleteProgram(v), glDeleteProgram(f), glDisableVertexAttribArray(loc);
    CHECK(take_err() == GL_NO_ERROR);
}

void test_subroutine_compute() {
    if (!listed_ext("GL_ARB_compute_shader")) return;
    const GLuint p = compute_program(SR "#extension GL_ARB_compute_shader : require\n#extension GL_ARB_shader_storage_buffer_object : require\n"
                                        "layout(local_size_x = 4) in; layout(std430) buffer B { uint v[]; };\nsubroutine uint F(uint a); subroutine(F) uint twice(uint a) { return a * 2u; } subroutine(F) uint sq(uint a) { return a * a; }\n"
                                        "subroutine uniform F f; void main() { v[gl_GlobalInvocationID.x] = f(gl_GlobalInvocationID.x + 1u); }");
    GLuint b;
    glGenBuffers(1, &b), glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, b), glBufferData(GL_SHADER_STORAGE_BUFFER, 16, nullptr, GL_DYNAMIC_COPY);
    glUseProgram(p);
    CHECK(stage_int(p, GL_COMPUTE_SHADER, GL_ACTIVE_SUBROUTINES) == 2 && stage_int(p, GL_VERTEX_SHADER, GL_ACTIVE_SUBROUTINES) == 0);
    for (GLuint k = 0; k < 2; ++k) {
        glUniformSubroutinesuiv(GL_COMPUTE_SHADER, 1, &k), glDispatchCompute(1, 1, 1), glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT);
        GLuint got[4] = {};
        glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, 16, got);
        CHECK(got[0] == (k ? 1u : 2u) && got[2] == (k ? 9u : 6u) && got[3] == (k ? 16u : 8u));
    }
    CHECK_ERR(glUniformSubroutinesuiv(GL_VERTEX_SHADER, 0, nullptr), GL_INVALID_OPERATION);
    glUseProgram(0), glDeleteProgram(p), glDeleteBuffers(1, &b);
    CHECK(take_err() == GL_NO_ERROR);
}

void test_subroutines() {
    HwScope hw;
    test_subroutine_queries();
    test_subroutine_draw();
    test_subroutine_pipeline();
    test_subroutine_compute();
    state_changed(kSgAll);
}
