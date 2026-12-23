// GL_ARB_gpu_shader_fp64 and GL_ARB_vertex_attrib_64bit: included by gl_glsl_test.cc inside its namespace
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#define FP "#version 150\n#extension GL_ARB_gpu_shader_fp64 : require\n"
#define VA FP "#extension GL_ARB_vertex_attrib_64bit : require\n#extension GL_ARB_explicit_attrib_location : require\n"
constexpr const char* kGreenFs = "#version 150\nout vec4 o; void main() { o = vec4(0, 1, 0, 1); }";

// Draws n points into a feedback buffer of doubles
std::vector<double> captured(size_t doubles, GLsizei n, GLsizei instances = 1, bool immediate = false) {
    std::vector<double> d(doubles, -99.0);
    GLuint b;
    glGenBuffers(1, &b), glBindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER, 0, b);
    glBufferData(GL_TRANSFORM_FEEDBACK_BUFFER, GLsizeiptr(doubles * 8), d.data(), GL_STREAM_READ);
    glEnable(GL_RASTERIZER_DISCARD), glBeginTransformFeedback(GL_POINTS);
    if (immediate) {
        glBegin(GL_POINTS);
        for (GLsizei i = 0; i < n; ++i) {
            glVertexAttribL4d(2, i + 1.0 / 3, i + 2.0 / 3, -i - 1e-200, 1e300);
            glVertexAttribL2d(0, i * 0.1, 7.0);
        }
        glEnd();
    } else {
        glDrawArraysInstanced(GL_POINTS, 0, n, instances);
    }
    glEndTransformFeedback(), glDisable(GL_RASTERIZER_DISCARD);
    glGetBufferSubData(GL_TRANSFORM_FEEDBACK_BUFFER, 0, GLsizeiptr(doubles * 8), d.data());
    glBindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER, 0, 0), glDeleteBuffers(1, &b);
    CHECK(take_err() == GL_NO_ERROR);
    return d;
}

void test_fp64_uniforms() {
    const GLuint p = xfb_program(FP "uniform double a; uniform dvec2 b; uniform dvec3 c[3]; uniform dvec4 d; uniform dmat3x2 m; uniform dmat2x3 n[2]; uniform float f; uniform bool t;\n"
                                    "uniform ivec2 iv; flat out double o[6]; flat out dvec3 o2; flat out dmat2x3 o3;\n"
                                    "void main() { gl_Position = vec4(iv, 0, 1); o[0] = a; o[1] = b.y + f; o[2] = c[1].z; o[3] = d.w; o[4] = m[2].y; o[5] = t ? 1.0lf : 0.0lf; o2 = c[2]; o3 = n[1]; }",
                                 kGreenFs, {"o", "o2", "o3"}, GL_INTERLEAVED_ATTRIBS);
    glUseProgram(p);
    auto at = [&](const char* s) { return glGetUniformLocation(p, s); };
    const double k3 = 1.0 / 3, c[9] = {1, 2, 3, 4, 5, k3, 1e300, -1e-300, 9}, m[6] = {1, 2, 3, 4, 5, 6 + k3};
    const double n[12] = {1, 2, 3, 4, 5, 6, 7, 8 + k3, 9, 10, 11, 12};
    glUniform1d(at("a"), k3), glUniform2d(at("b"), 1, 2 + k3), glUniform3dv(at("c"), 3, c), glUniform4d(at("d"), 1, 2, 3, -k3);
    glUniformMatrix3x2dv(at("m"), 1, GL_FALSE, m), glUniformMatrix2x3dv(at("n"), 2, GL_TRUE, n), glUniform1f(at("f"), 0.5f), glUniform1i(at("t"), 5);
    CHECK(take_err() == GL_NO_ERROR);
    std::vector<double> v = captured(15, 1);
    const double want[15] = {k3, 2.5 + k3, k3, -k3, 6 + k3, 1, 1e300, -1e-300, 9, 7, 9, 11, 8 + k3, 10, 12};
    for (int i = 0; i < 15; ++i) {
        if (v[size_t(i)] != want[i]) std::printf("  value %d: %.17g want %.17g\n", i, v[size_t(i)], want[i]);
        CHECK(v[size_t(i)] == want[i]);
    }
    // Queries convert to the type asked for
    double d[8] = {};
    float f[8] = {};
    GLint i[4] = {};
    GLuint u[4] = {};
    glGetUniformdv(p, at("c[1]"), d), glGetUniformfv(p, at("c[1]"), f), glGetUniformiv(p, at("d"), i), glGetUniformuiv(p, at("d"), u);
    CHECK(d[0] == 4 && d[1] == 5 && d[2] == k3 && f[0] == 4 && f[2] == float(k3) && i[1] == 2 && i[3] == 0 && u[2] == 3 && u[3] == 0);
    glGetUniformiv(p, at("c[2]"), i), glGetUniformuiv(p, at("c[2]"), u);
    CHECK(i[0] == 0x7fffffff && i[1] == 0 && u[0] == ~0u && u[1] == 0);
    glGetUniformdv(p, at("n[1]"), d);
    CHECK(d[0] == 7 && d[1] == 9 && d[2] == 11 && d[3] == 8 + k3 && d[5] == 12);
    glGetUniformdv(p, at("f"), d), glGetUniformdv(p, at("t"), d + 1), glUniform2i(at("iv"), -3, 4), glGetUniformdv(p, at("iv"), d + 2);
    CHECK(d[0] == 0.5 && d[1] == 1 && d[2] == -3 && d[3] == 4 && take_err() == GL_NO_ERROR);
    CHECK_ERR(glGetnUniformdv(p, at("c"), 23, d), GL_INVALID_OPERATION);
    CHECK_ERR(glGetnUniformdv(p, at("c"), 24, d), GL_NO_ERROR);
    CHECK(d[0] == 1 && d[2] == 3);
    // Every mismatch of type and size
    CHECK_ERR(glUniform1f(at("a"), 1), GL_INVALID_OPERATION);
    CHECK_ERR(glUniform1i(at("a"), 1), GL_INVALID_OPERATION);
    CHECK_ERR(glUniform1d(at("f"), 1), GL_INVALID_OPERATION);
    CHECK_ERR(glUniform1d(at("t"), 1), GL_INVALID_OPERATION);
    CHECK_ERR(glUniform2d(at("a"), 1, 2), GL_INVALID_OPERATION);
    CHECK_ERR(glUniform1d(at("b"), 1), GL_INVALID_OPERATION);
    CHECK_ERR(glUniform2dv(at("m"), 1, m), GL_INVALID_OPERATION);
    CHECK_ERR(glUniform1dv(at("a"), 2, m), GL_INVALID_OPERATION);
    CHECK_ERR(glUniform1dv(at("a"), -1, m), GL_INVALID_VALUE);
    CHECK_ERR(glUniformMatrix3x2fv(at("m"), 1, GL_FALSE, f), GL_INVALID_OPERATION);
    CHECK_ERR(glUniformMatrix2x3dv(at("m"), 1, GL_FALSE, m), GL_INVALID_OPERATION);
    CHECK_ERR(glUniform1d(-1, 1), GL_NO_ERROR);
    // Without a program in use, and from a display list
    glUseProgram(0);
    const double two[2] = {20, 21};
    glProgramUniform1d(p, at("a"), 2 * k3), glProgramUniform2dv(p, at("b"), 1, two), glProgramUniformMatrix3x2dv(p, at("m"), 1, GL_FALSE, n);
    glGetUniformdv(p, at("a"), d), glGetUniformdv(p, at("b"), d + 1), d[7] = d[2], glGetUniformdv(p, at("m"), d + 1);
    CHECK(d[0] == 2 * k3 && d[7] == 21 && d[1] == 1 && d[6] == 6 && take_err() == GL_NO_ERROR);
    CHECK_ERR(glProgramUniform1d(99999, 0, 1), GL_INVALID_VALUE);
    const GLuint dl = glGenLists(1);
    glUseProgram(p), glNewList(dl, GL_COMPILE), glUniform4d(at("d"), 5, 6, 7, 8 + k3), glUniformMatrix3x2dv(at("m"), 1, GL_FALSE, c), glEndList();
    glGetUniformdv(p, at("d"), d);
    CHECK(d[3] == -k3);
    glCallList(dl), glGetUniformdv(p, at("d"), d), glGetUniformdv(p, at("m"), d + 1);
    CHECK(d[0] == 5 && d[1] == 1 && d[6] == k3 && take_err() == GL_NO_ERROR);
    glDeleteLists(dl, 1);
    // Types in the queries
    const struct { const char* name; GLenum type; GLint size; } kTypes[] = {
        {"a", GL_DOUBLE, 1}, {"b", GL_DOUBLE_VEC2, 1}, {"c[0]", GL_DOUBLE_VEC3, 3}, {"d", GL_DOUBLE_VEC4, 1}, {"m", GL_DOUBLE_MAT3x2, 1}, {"n[0]", GL_DOUBLE_MAT2x3, 2}};
    for (const auto& t : kTypes) {
        const GLchar* nm = t.name;
        GLuint at_ = 0;
        GLint size = 0, loc = -1;
        GLenum type = 0;
        glGetUniformIndices(p, 1, &nm, &at_), glGetActiveUniform(p, at_, 0, nullptr, &size, &type, nullptr);
        const GLenum props[3] = {GL_TYPE, GL_ARRAY_SIZE, GL_LOCATION};
        GLint r[3] = {};
        glGetProgramResourceiv(p, GL_UNIFORM, glGetProgramResourceIndex(p, GL_UNIFORM, nm), 3, props, 3, nullptr, r);
        loc = at(nm);
        CHECK(type == t.type && size == t.size && GLenum(r[0]) == t.type && r[1] == t.size && r[2] == loc);
    }
    GLenum type = 0;
    GLsizei size = 0;
    glGetTransformFeedbackVarying(p, 2, 0, nullptr, &size, &type, nullptr);
    CHECK(type == GL_DOUBLE_MAT2x3 && size == 1 && take_err() == GL_NO_ERROR);
    glUseProgram(0), glDeleteProgram(p);
}

void test_attrib_64bit() {
    const char* vs = VA "layout(location = 0) in dvec2 pos; layout(location = 2) in dvec4 a; layout(location = 5) in dvec3 b; layout(location = 7) in dmat2x3 m; in float f; in double g;\n"
                        "flat out dvec2 p; flat out dvec4 a_; flat out dvec3 b_; flat out dmat2x3 m_; flat out dvec2 fg;\n"
                        "void main() { gl_Position = vec4(0, 0, 0, 1); p = pos; a_ = a; b_ = b; m_ = m; fg = dvec2(f, g); }";
    const GLuint p = glCreateProgram();
    glAttachShader(p, shader(GL_VERTEX_SHADER, vs)), glAttachShader(p, shader(GL_FRAGMENT_SHADER, kGreenFs));
    const GLchar* names[5] = {"p", "a_", "b_", "m_", "fg"};
    glTransformFeedbackVaryings(p, 5, names, GL_INTERLEAVED_ATTRIBS), glLinkProgram(p), glUseProgram(p);
    const GLint f = glGetAttribLocation(p, "f"), g = glGetAttribLocation(p, "g");
    CHECK(prog_int(p, GL_LINK_STATUS) && glGetAttribLocation(p, "m") == 7 && f > 0 && g > 0);
    struct Vtx { float f; double g, a[4], pos[2], b[3], m[6]; } data[4] = {};
    constexpr size_t kN = 17;
    auto value = [](int v, size_t i) { return (v * 100 + int(i)) / 3.0; };
    for (int v = 0; v < 4; ++v) {
        double* to[17];
        for (size_t i = 0; i < 2; ++i) to[i] = &data[v].pos[i];
        for (size_t i = 0; i < 4; ++i) to[2 + i] = &data[v].a[i];
        for (size_t i = 0; i < 3; ++i) to[6 + i] = &data[v].b[i];
        for (size_t i = 0; i < 6; ++i) to[9 + i] = &data[v].m[i];
        for (size_t i = 0; i < 15; ++i) *to[i] = value(v, i);
        data[v].f = float(value(v, 15)), data[v].g = value(v, 16);
    }
    auto good = [&](const std::vector<double>& d, int from, size_t at = 0) {
        bool ok = true;
        for (size_t i = 0; i < kN; ++i) ok = ok && d[at + i] == (i == 15 ? double(float(value(from, i))) : value(from, i));
        return ok;
    };
    auto pointers = [&](uintptr_t base) {
        auto at = [base](size_t off) { return reinterpret_cast<const void*>(base + off); };
        glVertexAttribLPointer(0, 2, GL_DOUBLE, sizeof(Vtx), at(offsetof(Vtx, pos))), glVertexAttribLPointer(2, 4, GL_DOUBLE, sizeof(Vtx), at(offsetof(Vtx, a)));
        glVertexAttribLPointer(5, 3, GL_DOUBLE, sizeof(Vtx), at(offsetof(Vtx, b))), glVertexAttribLPointer(7, 3, GL_DOUBLE, sizeof(Vtx), at(offsetof(Vtx, m)));
        glVertexAttribLPointer(8, 3, GL_DOUBLE, sizeof(Vtx), at(offsetof(Vtx, m) + 24)), glVertexAttribPointer(GLuint(f), 1, GL_FLOAT, GL_FALSE, sizeof(Vtx), at(offsetof(Vtx, f)));
        glVertexAttribLPointer(GLuint(g), 1, GL_DOUBLE, sizeof(Vtx), at(offsetof(Vtx, g)));
    };
    const GLuint used[7] = {0, 2, 5, 7, 8, GLuint(f), GLuint(g)};
    for (GLuint i : used) glEnableVertexAttribArray(i);
    pointers(reinterpret_cast<uintptr_t>(data)); // client memory
    std::vector<double> d = captured(kN * 4, 4);
    for (int v = 0; v < 4; ++v) CHECK(good(d, v, size_t(v) * kN));
    GLuint b;
    glGenBuffers(1, &b), glBindBuffer(GL_ARRAY_BUFFER, b), glBufferData(GL_ARRAY_BUFFER, sizeof(data), data, GL_STATIC_DRAW);
    pointers(0);
    d = captured(kN * 4, 4);
    for (int v = 0; v < 4; ++v) CHECK(good(d, v, size_t(v) * kN));
    GLint v4[4] = {};
    glGetVertexAttribiv(2, GL_VERTEX_ATTRIB_ARRAY_LONG, v4), glGetVertexAttribiv(GLuint(f), GL_VERTEX_ATTRIB_ARRAY_LONG, v4 + 1);
    glGetVertexAttribiv(2, GL_VERTEX_ATTRIB_ARRAY_TYPE, v4 + 2), glGetVertexAttribiv(2, GL_VERTEX_ATTRIB_ARRAY_INTEGER, v4 + 3);
    CHECK(v4[0] == 1 && v4[1] == 0 && GLenum(v4[2]) == GL_DOUBLE && v4[3] == 0);
    // Instanced, through the binding points and their direct state form
    glVertexAttribLFormat(2, 4, GL_DOUBLE, offsetof(Vtx, a)), glVertexAttribBinding(2, 2), glBindVertexBuffer(2, b, 0, sizeof(Vtx)), glVertexBindingDivisor(2, 1);
    CHECK(take_err() == GL_NO_ERROR);
    d = captured(kN * 4, 2, 2);
    CHECK(d[0] == value(0, 0) && d[kN] == value(1, 0) && d[2] == value(0, 2) && d[kN + 5] == value(0, 5) && d[2 * kN + 2] == value(1, 2) && d[3 * kN + 5] == value(1, 5));
    glVertexBindingDivisor(2, 0);
    for (GLuint i : used) glDisableVertexAttribArray(i);
    // Current values, also from lists and glArrayElement
    for (GLuint i = 0; i < 3; ++i) glVertexAttribL3d(i == 2 ? 5 : 7 + i, value(3, i ? 0 : 9), 1e-310, -5);
    glVertexAttribL4d(2, 1, 2, 3, 1.0 / 3), glVertexAttribL2d(0, 4, 5), glVertexAttribL1d(GLuint(g), 6), glVertexAttrib1f(GLuint(f), 7);
    d = captured(kN, 1);
    CHECK(d[0] == 4 && d[1] == 5 && d[2] == 1 && d[4] == 3 && d[5] == 1.0 / 3 && d[7] == 1e-310 && d[8] == -5 && d[11] == -5 && d[14] == -5 && d[15] == 7 && d[16] == 6);
    double c[4] = {};
    glGetVertexAttribLdv(2, GL_CURRENT_VERTEX_ATTRIB, c);
    CHECK(c[0] == 1 && c[3] == 1.0 / 3);
    glGetVertexAttribLdv(GLuint(g), GL_CURRENT_VERTEX_ATTRIB, c);
    CHECK(c[0] == 6 && c[1] == 0 && c[2] == 0 && c[3] == 1);
    const GLuint dl = glGenLists(1);
    const double lv[4] = {11, 12, 13, 14.5};
    glNewList(dl, GL_COMPILE), glVertexAttribL4dv(2, lv), glEndList(), glCallList(dl), glDeleteLists(dl, 1);
    glGetVertexAttribLdv(2, GL_CURRENT_VERTEX_ATTRIB, c);
    CHECK(c[0] == 11 && c[3] == 14.5);
    glVertexAttribLPointer(2, 3, GL_DOUBLE, sizeof(Vtx), reinterpret_cast<void*>(offsetof(Vtx, a))), glEnableVertexAttribArray(2), glArrayElement(3), glDisableVertexAttribArray(2);
    glGetVertexAttribLdv(2, GL_CURRENT_VERTEX_ATTRIB, c);
    CHECK(c[0] == value(3, 2) && c[2] == value(3, 4) && c[3] == 1 && take_err() == GL_NO_ERROR);
    // Between glBegin and glEnd
    d = captured(kN * 3, 3, 1, true);
    for (int i = 0; i < 3; ++i) {
        const double* e = &d[size_t(i) * kN];
        CHECK(e[0] == i * 0.1 && e[1] == 7 && e[2] == i + 1.0 / 3 && e[3] == i + 2.0 / 3 && e[4] == -i - 1e-200 && e[5] == 1e300 && e[16] == 6);
    }
    // Errors
    CHECK_ERR(glVertexAttribLPointer(2, 4, GL_FLOAT, 0, nullptr), GL_INVALID_ENUM);
    CHECK_ERR(glVertexAttribLPointer(2, 5, GL_DOUBLE, 0, nullptr), GL_INVALID_VALUE);
    CHECK_ERR(glVertexAttribLPointer(2, GL_BGRA, GL_DOUBLE, 0, nullptr), GL_INVALID_VALUE);
    CHECK_ERR(glVertexAttribLPointer(99, 4, GL_DOUBLE, 0, nullptr), GL_INVALID_VALUE);
    CHECK_ERR(glVertexAttribLPointer(2, 4, GL_DOUBLE, -1, nullptr), GL_INVALID_VALUE);
    CHECK_ERR(glVertexAttribLFormat(2, 4, GL_FLOAT, 0), GL_INVALID_ENUM);
    CHECK_ERR(glVertexAttribL1d(99, 1), GL_INVALID_VALUE);
    GLuint vao;
    glCreateVertexArrays(1, &vao), glVertexArrayAttribLFormat(vao, 3, 2, GL_DOUBLE, 8);
    GLint r[2] = {};
    glGetVertexArrayIndexediv(vao, 3, GL_VERTEX_ATTRIB_ARRAY_LONG, r), glGetVertexArrayIndexediv(vao, 3, GL_VERTEX_ATTRIB_RELATIVE_OFFSET, r + 1);
    CHECK(r[0] == 1 && r[1] == 8 && take_err() == GL_NO_ERROR);
    CHECK_ERR(glVertexArrayAttribLFormat(9999, 3, 2, GL_DOUBLE, 8), GL_INVALID_OPERATION);
    glDeleteVertexArrays(1, &vao);
    glPushAttrib(GL_CURRENT_BIT), glVertexAttribL4d(2, 0, 0, 0, 0), glPopAttrib(), glGetVertexAttribLdv(2, GL_CURRENT_VERTEX_ATTRIB, c);
    CHECK(c[0] == 2 + 1.0 / 3 && c[3] == 1e300);
    for (GLuint i = 0; i < 16; ++i) glVertexAttribPointer(i, 4, GL_FLOAT, GL_FALSE, 0, nullptr), glVertexAttrib4f(i, 0, 0, 0, 1);
    glUseProgram(0), glDeleteProgram(p), glBindBuffer(GL_ARRAY_BUFFER, 0), glDeleteBuffers(1, &b);
    CHECK(take_err() == GL_NO_ERROR);
}

// gl_Vertex takes the array of attribute 0 whatever its type: the values of doubles are undefined, the draws go on
void test_vertex_doubles() {
    const GLuint p = xfb_program("#version 120\nvarying vec4 v; void main() { v = gl_Vertex; gl_Position = vec4(0, 0, 0, 1); }",
                                 "#version 120\nvarying vec4 v; void main() { gl_FragColor = v; }", {"v"}, GL_INTERLEAVED_ATTRIBS);
    glUseProgram(p);
    std::vector<double> data(16, 1.0 / 3); // of its own in the heap, for the address sanitizer
    GLuint b;
    glGenBuffers(1, &b);
    for (GLint size = 1; size <= 4; ++size)
        for (const bool vbo : {false, true}) {
            glBindBuffer(GL_ARRAY_BUFFER, vbo ? b : 0);
            if (vbo) glBufferData(GL_ARRAY_BUFFER, 4 * size * 8, data.data(), GL_STATIC_DRAW);
            const std::vector<double> tight(data.begin(), data.begin() + 4 * size);
            glVertexAttribLPointer(0, size, GL_DOUBLE, 0, vbo ? nullptr : tight.data()), glEnableVertexAttribArray(0);
            const std::vector<double> d = captured(10, 4); // of 32 floats
            CHECK(d[0] != -99.0 && d[7] != -99.0 && d[8] == -99.0);
            glDisableVertexAttribArray(0);
        }
    const float f[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    glBindBuffer(GL_ARRAY_BUFFER, 0), glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, 0, f), glEnableVertexAttribArray(0);
    const std::vector<double> d = captured(4, 2);
    CHECK(std::memcmp(d.data(), f, sizeof(f)) == 0);
    glDisableVertexAttribArray(0), glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, 0, nullptr);
    glUseProgram(0), glDeleteProgram(p), glDeleteBuffers(1, &b);
    CHECK(take_err() == GL_NO_ERROR);
}

// Doubles through every stage into a colour, and programs with them stored as binaries
void test_fp64_stages() {
    const char* vs = VA "layout(location = 0) in dvec2 pos; uniform dmat4 mvp; flat out dvec3 v; void main() { gl_Position = vec4(mvp * dvec4(pos, 0, 1)); v = dvec3(1, 2, 3) / 3; }";
    const char* gs = FP "layout(triangles) in; layout(triangle_strip, max_vertices = 3) out; flat in dvec3 v[]; flat out dvec3 w;\n"
                        "void main() { for (int i = 0; i < 3; ++i) { gl_Position = gl_in[i].gl_Position; w = v[i] * 3; EmitVertex(); } }";
    const char* fs = FP "#extension GL_ARB_uniform_buffer_object : require\nflat in dvec3 w; layout(std140) uniform B { dvec3 x; double y[2]; } bl; out vec4 o;\n"
                        "void main() { bool ok = all(lessThan(abs(w - dvec3(1, 2, 3)), dvec3(1e-14))) && bl.x == dvec3(4, 5, 6) && bl.y[1] == 8 + 1.0lf / 3; o = ok ? vec4(0, 1, 0, 1) : vec4(w, 1); }";
    GLuint p = gs_program(vs, gs, fs);
    const double k3 = 1.0 / 3, block[8] = {4, 5, 6, 0, 7, 0, 8 + k3, 0};
    GLuint b;
    glGenBuffers(1, &b), glBindBufferBase(GL_UNIFORM_BUFFER, 0, b), glBufferData(GL_UNIFORM_BUFFER, sizeof(block), block, GL_STATIC_DRAW);
    GLint off[3] = {}, stride[1] = {};
    const GLchar* names[] = {"B.x", "B.y"};
    GLuint idx[2] = {};
    glGetUniformIndices(p, 2, names, idx), glGetActiveUniformsiv(p, 2, idx, GL_UNIFORM_OFFSET, off), glGetActiveUniformsiv(p, 1, idx + 1, GL_UNIFORM_ARRAY_STRIDE, stride);
    glGetActiveUniformBlockiv(p, 0, GL_UNIFORM_BLOCK_DATA_SIZE, off + 2);
    CHECK(off[0] == 0 && off[1] == 32 && stride[0] == 16 && off[2] == 64);
    for (int pass = 0; pass < 2; ++pass) {
        const double id[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1}, tri[6] = {-1, -1, 3, -1, -1, 3};
        glUseProgram(p), glUniformMatrix4dv(glGetUniformLocation(p, "mvp"), 1, GL_FALSE, id);
        glVertexAttribLPointer(0, 2, GL_DOUBLE, 0, tri), glEnableVertexAttribArray(0);
        clear(0, 0, 0, 0), glDrawArrays(GL_TRIANGLES, 0, 3), glFinish();
        CHECK_PX(20, 20, 0xff00ff00u);
        std::vector<uint8_t> bin(size_t(prog_int(p, GL_PROGRAM_BINARY_LENGTH)));
        GLenum fmt = 0;
        glGetProgramBinary(p, GLsizei(bin.size()), nullptr, &fmt, bin.data()), glUseProgram(0), glDeleteProgram(p);
        p = glCreateProgram(), glProgramBinary(p, fmt, bin.data(), GLsizei(bin.size()));
        CHECK(prog_int(p, GL_LINK_STATUS) && take_err() == GL_NO_ERROR);
    }
    glUseProgram(0), glDeleteProgram(p), glDeleteBuffers(1, &b);
    glDisableVertexAttribArray(0), glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, 0, nullptr);
    CHECK(take_err() == GL_NO_ERROR);
}

void test_fp64() {
    HwScope hw;
    CHECK(listed_ext("GL_ARB_gpu_shader_fp64") && listed_ext("GL_ARB_vertex_attrib_64bit"));
    if (!listed_ext("GL_ARB_gpu_shader_fp64")) return;
    test_fp64_uniforms();
    test_attrib_64bit();
    test_vertex_doubles();
    test_fp64_stages();
}
