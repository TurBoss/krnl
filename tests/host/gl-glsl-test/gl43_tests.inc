// Shader storage buffers, atomic counters, images and compute shaders (OpenGL 4.2 and 4.3): included by
// gl_glsl_test.cc inside its namespace
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

struct DataBuffer {
    GLuint id = 0;
    GLenum target;
    size_t words;
    DataBuffer(GLenum t, const std::vector<uint32_t>& v) : target(t), words(v.size()) {
        glGenBuffers(1, &id), glBindBuffer(t, id), glBufferData(t, GLsizeiptr(v.size() * 4), v.data(), GL_DYNAMIC_COPY);
    }
    std::vector<uint32_t> get() {
        std::vector<uint32_t> v(words);
        glBindBuffer(target, id), glGetBufferSubData(target, 0, GLsizeiptr(words * 4), v.data());
        return v;
    }
    ~DataBuffer() { glDeleteBuffers(1, &id); }
};

GLuint compute_program(const char* src) {
    const GLuint p = glCreateProgram(), s = shader(GL_COMPUTE_SHADER, src);
    GLint ok = 0;
    glAttachShader(p, s), glDeleteShader(s), glLinkProgram(p), glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[512];
        glGetProgramInfoLog(p, sizeof(log), nullptr, log), std::printf("link failed: %s\n", log);
    }
    CHECK(ok);
    return p;
}

GLint resource_prop(GLuint p, GLenum iface, GLuint i, GLenum prop) {
    GLint v = -77;
    glGetProgramResourceiv(p, iface, i, 1, &prop, 1, nullptr, &v);
    return v;
}

#define V15 "#version 150\n"
#define SSBO "#extension GL_ARB_shader_storage_buffer_object : require\n"
#define COUNTERS "#extension GL_ARB_shader_atomic_counters : require\n"
#define IMAGES "#extension GL_ARB_shader_image_load_store : require\n"
#define CS "#version 330\n#extension GL_ARB_compute_shader : require\n"
constexpr const char* kPointVs = V15 "in vec4 p; void main() { gl_Position = p; }";

void draw_point() {
    glVertexAttrib4f(0, 0, 0, 0, 1);
    glDrawArrays(GL_POINTS, 0, 1);
}

// --- GL_ARB_shader_storage_buffer_object ----------------------------------------------------------------------------
void test_storage_buffers() {
    HwScope hw;
    CHECK(listed_ext("GL_ARB_shader_storage_buffer_object"));
    if (!listed_ext("GL_ARB_shader_storage_buffer_object")) return;
    const auto flog = [](const char* s) { return compile_log(GL_FRAGMENT_SHADER, s); };
    CHECK(flog(V15 "buffer B { float a; }; void main() {}") != "");
    CHECK(flog(V15 SSBO "layout(std430) uniform B { float a; }; void main() {}") != "");
    CHECK(flog(V15 SSBO "readonly buffer B { float a; }; void main() { a = 1; }") != "");
    CHECK(flog(V15 SSBO "writeonly buffer B { float a; }; out vec4 o; void main() { o = vec4(a); }") != "");
    CHECK(flog(V15 SSBO "buffer B { readonly float a; float b; }; void main() { b = 1; a = 2; }") != "");
    CHECK(flog(V15 SSBO "buffer float a; void main() {}") != "");
    CHECK(flog(V15 SSBO "buffer B { float a; }; void main() { atomicAdd(a, 1.0); }") != "");
    CHECK(flog(V15 SSBO "void main() { uint a = 0u; atomicAdd(a, 1u); }") != "");
    CHECK(flog(V15 SSBO "layout(std430, binding = 1) coherent restrict volatile buffer B { uint a[]; } b[2]; void main() { b[1].a[3] = uint(b[0].a.length()); }") == "" ||
          flog(V15 SSBO "layout(std430) buffer B { uint a[]; } b[2]; void main() { b[1].a[3] = uint(b[0].a.length()); }") == "");

    const GLuint p = program(kPointVs, V15 SSBO
        "layout(std430) buffer First { uint n; float f[3]; vec3 v; int tail[]; };\n"
        "layout(std140) buffer Second { mat2x3 m; uint at; uint old[]; } two;\n"
        "uniform int i; out vec4 o;\n"
        "void main() {\n"
        "    n = uint(tail.length()); f[i] = 2.5; v.yz = vec2(7.0, 8.0); tail[i + 1] = -5;\n"
        "    two.m[1] = vec3(1, 2, 3);\n"
        "    two.old[0] = atomicAdd(two.at, 4u); two.old[1] = atomicMax(two.at, 100u); two.old[2] = atomicCompSwap(two.at, 100u, 9u);\n"
        "    two.old[3] = atomicExchange(two.at, 1u);\n"
        "    o = vec4(float(two.at));\n"
        "}", "p");
    GLint n = 0, v = 0;
    glGetProgramInterfaceiv(p, GL_SHADER_STORAGE_BLOCK, GL_ACTIVE_RESOURCES, &n);
    CHECK(n == 2);
    const GLuint a = glGetProgramResourceIndex(p, GL_SHADER_STORAGE_BLOCK, "First"), b = glGetProgramResourceIndex(p, GL_SHADER_STORAGE_BLOCK, "Second");
    CHECK(a < 2 && b < 2 && a != b);
    CHECK(resource_prop(p, GL_SHADER_STORAGE_BLOCK, a, GL_BUFFER_DATA_SIZE) == 32);
    CHECK(resource_prop(p, GL_SHADER_STORAGE_BLOCK, a, GL_NUM_ACTIVE_VARIABLES) == 4 && resource_prop(p, GL_SHADER_STORAGE_BLOCK, a, GL_REFERENCED_BY_FRAGMENT_SHADER) == 1);
    CHECK(resource_prop(p, GL_SHADER_STORAGE_BLOCK, a, GL_REFERENCED_BY_VERTEX_SHADER) == 0);
    const GLuint t = glGetProgramResourceIndex(p, GL_BUFFER_VARIABLE, "tail"), m = glGetProgramResourceIndex(p, GL_BUFFER_VARIABLE, "Second.m");
    CHECK(t != GL_INVALID_INDEX && m != GL_INVALID_INDEX);
    CHECK(resource_prop(p, GL_BUFFER_VARIABLE, t, GL_OFFSET) == 28 && resource_prop(p, GL_BUFFER_VARIABLE, t, GL_ARRAY_SIZE) == 0);
    CHECK(resource_prop(p, GL_BUFFER_VARIABLE, t, GL_ARRAY_STRIDE) == 4 && GLuint(resource_prop(p, GL_BUFFER_VARIABLE, t, GL_BLOCK_INDEX)) == a);
    CHECK(resource_prop(p, GL_BUFFER_VARIABLE, m, GL_MATRIX_STRIDE) == 16 && resource_prop(p, GL_BUFFER_VARIABLE, m, GL_IS_ROW_MAJOR) == 0);
    CHECK_ERR(glGetProgramResourceLocation(p, GL_BUFFER_VARIABLE, "tail"), GL_INVALID_ENUM);
    CHECK_ERR(glShaderStorageBlockBinding(p, 2, 0), GL_INVALID_VALUE);
    glGetIntegerv(GL_MAX_SHADER_STORAGE_BUFFER_BINDINGS, &v);
    CHECK_ERR(glShaderStorageBlockBinding(p, 0, GLuint(v)), GL_INVALID_VALUE);
    glShaderStorageBlockBinding(p, a, 3), glShaderStorageBlockBinding(p, b, 5);
    CHECK(resource_prop(p, GL_SHADER_STORAGE_BLOCK, b, GL_BUFFER_BINDING) == 5 && take_err() == GL_NO_ERROR);
    glGetIntegerv(GL_SHADER_STORAGE_BUFFER_OFFSET_ALIGNMENT, &v);
    CHECK(v > 0 && v <= 256);

    const size_t pad = size_t(v) / 4;
    std::vector<uint32_t> init(pad + 16, 0x11111111u);
    DataBuffer x(GL_SHADER_STORAGE_BUFFER, init), y(GL_SHADER_STORAGE_BUFFER, std::vector<uint32_t>(28, 5u));
    CHECK_ERR(glBindBufferRange(GL_SHADER_STORAGE_BUFFER, 3, x.id, 4, 64), GL_INVALID_VALUE);
    glBindBufferRange(GL_SHADER_STORAGE_BUFFER, 3, x.id, v, 60), glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 5, y.id);
    GLint at = 0;
    glGetIntegerIndexedvEXT(GL_SHADER_STORAGE_BUFFER_START, 3, &at); CHECK(at == v);
    glGetIntegerIndexedvEXT(GL_SHADER_STORAGE_BUFFER_SIZE, 3, &at); CHECK(at == 60);
    glGetIntegerIndexedvEXT(GL_SHADER_STORAGE_BUFFER_BINDING, 5, &at); CHECK(GLuint(at) == y.id);
    FloatTarget rt(1, 1);
    glUseProgram(p), glUniform1i(glGetUniformLocation(p, "i"), 1);
    draw_point(), glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT);
    const std::vector<uint32_t> r = x.get(), s = y.get();
    const uint32_t* q = &r[pad];
    const auto f = [](float w) { return __builtin_bit_cast(uint32_t, w); };
    CHECK(q[0] == 8 && q[1] == 0x11111111u && q[2] == f(2.5f) && q[4] == 0x11111111u && q[5] == f(7) && q[6] == f(8)); // (60 - 28) / 4
    CHECK(q[7] == 0x11111111u && q[9] == uint32_t(-5) && q[10] == 0x11111111u && r[pad - 1] == 0x11111111u);
    CHECK(s[0] == 5 && s[4] == f(1) && s[6] == f(3) && s[7] == 5 && s[8] == 1);
    CHECK(s[12] == 5 && s[16] == 9 && s[20] == 100 && s[24] == 9);
    rt.read();
    CHECK(rt.at(0, 0)[0] == 1.0f);
    // Writes are seen by later draws as vertices, uniforms and copies
    draw_point(), glFinish();
    CHECK(y.get()[12] == 1);
    glCopyBufferSubData(GL_SHADER_STORAGE_BUFFER, GL_SHADER_STORAGE_BUFFER, 0, 48, 16);
    // Without a buffer reads give 0 and writes go nowhere
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 5, 0), draw_point(), rt.read();
    CHECK(rt.at(0, 0)[0] == 0.0f && take_err() == GL_NO_ERROR);
    glUseProgram(0), glDeleteProgram(p);

    // Implicitly sized members have the size their indices ask for
    const GLuint im = program(kPointVs, V15 SSBO "buffer B { uint a[]; uint b[]; }; out vec4 o; void main() { a[2] = 1u; b[0] = 2u; o = vec4(0); }", "p");
    CHECK(resource_prop(im, GL_BUFFER_VARIABLE, glGetProgramResourceIndex(im, GL_BUFFER_VARIABLE, "a"), GL_ARRAY_SIZE) == 3);
    glDeleteProgram(im);
    CHECK(link_log({{GL_VERTEX_SHADER, kPointVs}, {GL_FRAGMENT_SHADER, V15 SSBO "uniform int i; buffer B { uint a[]; uint b[]; }; void main() { a[i] = 1u; }"}}) != "");
    // Blocks of the same name have to agree
    CHECK(link_log({{GL_VERTEX_SHADER, V15 SSBO "buffer B { uint a; }; void main() { gl_Position = vec4(float(a)); }"},
                    {GL_FRAGMENT_SHADER, V15 SSBO "buffer B { int a; }; void main() { gl_FragColor = vec4(float(a)); }"}}) != "");
}

// --- GL_ARB_shader_atomic_counters, GL_ARB_shader_atomic_counter_ops ------------------------------------------------
void test_atomic_counters() {
    HwScope hw;
    CHECK(listed_ext("GL_ARB_shader_atomic_counters") && listed_ext("GL_ARB_shader_atomic_counter_ops"));
    if (!listed_ext("GL_ARB_shader_atomic_counters")) return;
    const auto flog = [](const char* s) { return compile_log(GL_FRAGMENT_SHADER, s); };
    CHECK(flog(V15 COUNTERS "uniform atomic_uint a; void main() {}") != "");                                // no binding
    CHECK(flog(V15 COUNTERS "layout(binding = 0) uniform atomic_uint a; void main() { a = a; }") != "");
    CHECK(flog(V15 COUNTERS "layout(binding = 0, offset = 2) uniform atomic_uint a; void main() {}") != "");
    CHECK(link_log({{GL_VERTEX_SHADER, kPointVs}, {GL_FRAGMENT_SHADER, V15 COUNTERS "layout(binding = 0, offset = 4) uniform atomic_uint a; layout(binding = 0, offset = 4) uniform atomic_uint b;\n"
                                                        "out vec4 o; void main() { o = vec4(float(atomicCounter(a) + atomicCounter(b))); }"}}) != "");
    CHECK(flog(V15 COUNTERS "layout(binding = 99) uniform atomic_uint a; void main() {}") != "");
    CHECK(flog(V15 COUNTERS "layout(binding = 0) uniform atomic_uint a; void main() { atomicCounterAddARB(a, 2u); }") != "");
    const GLuint p = program(kPointVs, V15 COUNTERS "#extension GL_ARB_shader_atomic_counter_ops : require\n"
        "layout(binding = 2, offset = 4) uniform atomic_uint a[2]; layout(binding = 2) uniform atomic_uint b; layout(binding = 1) uniform atomic_uint c;\n"
        "uniform int i; out vec4 o;\n"
        "void main() {\n"
        "    uint x = atomicCounterIncrement(a[i]), y = atomicCounterDecrement(b), z = atomicCounterAddARB(c, 5u);\n"
        "    uint w = atomicCounterSubtractARB(c, 1u) + atomicCounterMaxARB(c, 90u) + atomicCounterCompSwapARB(c, 90u, 70u);\n"
        "    o = vec4(float(x), float(y), float(z), float(w));\n"
        "}", "p");
    GLint n = 0, v = 0;
    glGetProgramiv(p, GL_ACTIVE_ATOMIC_COUNTER_BUFFERS, &n);
    CHECK(n == 2);
    GLuint two = 0;
    for (GLuint i = 0; i < 2; ++i) {
        glGetActiveAtomicCounterBufferiv(p, i, GL_ATOMIC_COUNTER_BUFFER_BINDING, &v);
        if (v == 2) two = i;
    }
    glGetActiveAtomicCounterBufferiv(p, two, GL_ATOMIC_COUNTER_BUFFER_DATA_SIZE, &v); CHECK(v == 16);
    glGetActiveAtomicCounterBufferiv(p, two, GL_ATOMIC_COUNTER_BUFFER_ACTIVE_ATOMIC_COUNTERS, &v); CHECK(v == 2);
    glGetActiveAtomicCounterBufferiv(p, two, GL_ATOMIC_COUNTER_BUFFER_REFERENCED_BY_FRAGMENT_SHADER, &v); CHECK(v == 1);
    CHECK_ERR(glGetActiveAtomicCounterBufferiv(p, 2, GL_ATOMIC_COUNTER_BUFFER_BINDING, &v), GL_INVALID_VALUE);
    const GLuint bi = glGetProgramResourceIndex(p, GL_UNIFORM, "b");
    CHECK(GLuint(resource_prop(p, GL_UNIFORM, bi, GL_ATOMIC_COUNTER_BUFFER_INDEX)) == two && resource_prop(p, GL_UNIFORM, bi, GL_OFFSET) == 12);
    CHECK(glGetUniformLocation(p, "b") == -1);
    CHECK_ERR(glGetProgramResourceIndex(p, GL_ATOMIC_COUNTER_BUFFER, "b"), GL_INVALID_ENUM);
    DataBuffer x(GL_ATOMIC_COUNTER_BUFFER, {1, 2, 30, 4}), y(GL_ATOMIC_COUNTER_BUFFER, {6});
    glBindBufferBase(GL_ATOMIC_COUNTER_BUFFER, 2, x.id), glBindBufferBase(GL_ATOMIC_COUNTER_BUFFER, 1, y.id);
    FloatTarget rt(1, 1);
    glUseProgram(p), glUniform1i(glGetUniformLocation(p, "i"), 1), draw_point(), rt.read();
    const float* o = rt.at(0, 0);
    CHECK(o[0] == 30 && o[1] == 3 && o[2] == 6 && o[3] == 11 + 10 + 90);
    CHECK((x.get() == std::vector<uint32_t>{1, 2, 31, 3}) && y.get()[0] == 70 && take_err() == GL_NO_ERROR);
    glUseProgram(0), glDeleteProgram(p);
}

// --- GL_ARB_shader_image_load_store, GL_ARB_shader_image_size -------------------------------------------------------
void test_images() {
    HwScope hw;
    CHECK(listed_ext("GL_ARB_shader_image_load_store") == g_fmt_caps && listed_ext("GL_ARB_shader_image_size") == g_fmt_caps);
    if (!listed_ext("GL_ARB_shader_image_load_store")) return;
    const auto flog = [](const char* s) { return compile_log(GL_FRAGMENT_SHADER, s); };
    CHECK(flog(V15 IMAGES "uniform image2D i; out vec4 o; void main() { o = imageLoad(i, ivec2(0)); }") != "");                // needs a format
    CHECK(flog(V15 IMAGES "layout(r32ui) uniform image2D i; void main() {}") != "");
    CHECK(flog(V15 IMAGES "layout(rgba8) readonly uniform image2D i; void main() { imageStore(i, ivec2(0), vec4(1)); }") != "");
    CHECK(flog(V15 IMAGES "layout(rg32ui) uniform uimage2D i; void main() { imageAtomicAdd(i, ivec2(0), 1u); }") != "");
    CHECK(flog(V15 IMAGES "layout(rgba8) uniform image2D i; void f(image2D x) {} void main() { f(i); }") == "");
    CHECK(flog(V15 IMAGES "layout(rgba8) coherent uniform image2D i; void f(writeonly image2D x) {} void main() { f(i); }") != "");
    CHECK(flog(V15 IMAGES "writeonly uniform image2D i; out vec4 o; void main() { o = vec4(imageSize(i), 0, 0); }") != "");      // GL_ARB_shader_image_size

    GLuint t[4];
    GLint v = 0;
    glGenTextures(4, t), glBindTexture(GL_TEXTURE_2D, t[0]), glTexImage2D(GL_TEXTURE_2D, 0, GL_R32UI, 4, 2, 0, GL_RED_INTEGER, GL_UNSIGNED_INT, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
    uint8_t px[8 * 8 * 4];
    for (size_t i = 0; i < sizeof(px); ++i) px[i] = uint8_t(i * 3);
    glBindTexture(GL_TEXTURE_2D, t[1]), glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
    glGetTexParameteriv(GL_TEXTURE_2D, GL_IMAGE_FORMAT_COMPATIBILITY_TYPE, &v); CHECK(v == GL_IMAGE_FORMAT_COMPATIBILITY_BY_SIZE);
    glBindTexture(GL_TEXTURE_3D, t[2]), glTexImage3D(GL_TEXTURE_3D, 0, GL_RGBA16F, 4, 4, 4, 0, GL_RGBA, GL_FLOAT, nullptr);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MAX_LEVEL, 0);

    CHECK_ERR(glBindImageTexture(99, t[0], 0, GL_FALSE, 0, GL_READ_ONLY, GL_R32UI), GL_INVALID_VALUE);
    CHECK_ERR(glBindImageTexture(0, t[0], -1, GL_FALSE, 0, GL_READ_ONLY, GL_R32UI), GL_INVALID_VALUE);
    CHECK_ERR(glBindImageTexture(0, t[0], 0, GL_FALSE, -1, GL_READ_ONLY, GL_R32UI), GL_INVALID_VALUE);
    CHECK_ERR(glBindImageTexture(0, t[0], 0, GL_FALSE, 0, GL_READ_ONLY, GL_RGB8), GL_INVALID_VALUE);
    CHECK_ERR(glBindImageTexture(0, 4711, 0, GL_FALSE, 0, GL_READ_ONLY, GL_R32UI), GL_INVALID_VALUE);
    glGetIntegerIndexedvEXT(GL_IMAGE_BINDING_FORMAT, 0, &v); CHECK(v == GL_R8);
    glBindImageTexture(0, t[0], 0, GL_FALSE, 0, GL_READ_WRITE, GL_R32UI), glBindImageTexture(1, t[1], 0, GL_FALSE, 0, GL_READ_WRITE, GL_RGBA8);
    glBindImageTexture(2, t[2], 0, GL_FALSE, 2, GL_WRITE_ONLY, GL_RGBA16F);
    glGetIntegerIndexedvEXT(GL_IMAGE_BINDING_LAYER, 2, &v); CHECK(v == 2);
    glGetIntegerIndexedvEXT(GL_IMAGE_BINDING_ACCESS, 2, &v); CHECK(v == GL_WRITE_ONLY);

    const GLuint p = program(kPointVs, V15 IMAGES "#extension GL_ARB_shader_image_size : require\n"
        "layout(r32ui) uniform uimage2D a; layout(rgba8) uniform image2D b; writeonly uniform image2D c; out vec4 o;\n"
        "void main() {\n"
        "    uint old = imageAtomicAdd(a, ivec2(3, 1), 7u); imageAtomicMax(a, ivec2(3, 1), 20u); old += imageAtomicCompSwap(a, ivec2(3, 1), 20u, 4u);\n"
        "    vec4 l = imageLoad(b, ivec2(2, 5)); imageStore(b, ivec2(1, 0), l.bgra); imageStore(b, ivec2(8, 0), vec4(1));\n"
        "    imageStore(c, ivec2(1, 2), vec4(imageSize(a), imageSize(b)));\n"
        "    o = vec4(float(old), l.r * 255.0, vec2(imageSize(c)));\n"
        "}", "p");
    glUseProgram(p);
    glUniform1i(glGetUniformLocation(p, "a"), 0), glUniform1i(glGetUniformLocation(p, "b"), 1), glUniform1i(glGetUniformLocation(p, "c"), 2);
    CHECK_ERR(glUniform1i(glGetUniformLocation(p, "c"), 99), GL_INVALID_VALUE);
    CHECK_ERR(glUniform1f(glGetUniformLocation(p, "c"), 1), GL_INVALID_OPERATION);
    glGetUniformiv(p, glGetUniformLocation(p, "c"), &v); CHECK(v == 2);
    CHECK(resource_prop(p, GL_UNIFORM, glGetProgramResourceIndex(p, GL_UNIFORM, "a"), GL_TYPE) == GL_UNSIGNED_INT_IMAGE_2D);
    FloatTarget rt(1, 1);
    const uint32_t zero = 0;
    glBindTexture(GL_TEXTURE_2D, t[0]), glTexSubImage2D(GL_TEXTURE_2D, 0, 3, 1, 1, 1, GL_RED_INTEGER, GL_UNSIGNED_INT, &zero);
    draw_point(), glMemoryBarrier(GL_ALL_BARRIER_BITS), rt.read();
    const float* o = rt.at(0, 0);
    const uint8_t* src = &px[(5 * 8 + 2) * 4];
    CHECK(o[0] == 20 && near(uint32_t(o[1] + 0.5f), src[0], 0) && o[2] == 4 && o[3] == 4);
    uint32_t got[8] = {};
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RED_INTEGER, GL_UNSIGNED_INT, got); CHECK(got[7] == 4);
    uint8_t back[sizeof(px)] = {};
    glBindTexture(GL_TEXTURE_2D, t[1]), glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, back);
    CHECK(back[4] == src[2] && back[5] == src[1] && back[6] == src[0] && back[7] == src[3] && !std::memcmp(back + 8, px + 8, sizeof(px) - 8) && !std::memcmp(back, px, 4));
    float vol[4 * 4 * 4 * 4] = {};
    glBindTexture(GL_TEXTURE_3D, t[2]), glGetTexImage(GL_TEXTURE_3D, 0, GL_RGBA, GL_FLOAT, vol);
    const float* w = &vol[((2 * 4 + 2) * 4 + 1) * 4];
    CHECK(w[0] == 4 && w[1] == 2 && w[2] == 8 && w[3] == 8);
    // The texture an image was written to is drawn to and from as before
    GLuint fb;
    glGenFramebuffers(1, &fb), glBindFramebuffer(GL_FRAMEBUFFER, fb), glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t[1], 0);
    uint8_t one[4] = {};
    glReadPixels(1, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, one); CHECK(one[0] == src[2] && one[2] == src[0]);
    glClearColor(1, 0, 0.5f, 0), glClear(GL_COLOR_BUFFER_BIT), glClearColor(0, 0, 0, 0);
    glBindTexture(GL_TEXTURE_2D, t[1]), glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, back);
    CHECK(back[0] == 255 && back[1] == 0 && (back[2] == 127 || back[2] == 128) && back[3] == 0);
    rt.bind(), glDeleteFramebuffers(1, &fb);
    // Formats of other texel sizes, and levels the texture does not have, cannot be accessed
    glBindImageTexture(1, t[1], 0, GL_FALSE, 0, GL_READ_WRITE, GL_RGBA16F), draw_point(), rt.read(); CHECK(o[1] == 0.0f);
    glBindImageTexture(1, t[1], 3, GL_FALSE, 0, GL_READ_WRITE, GL_RGBA8), draw_point(), rt.read(); CHECK(o[1] == 0.0f);
    CHECK(take_err() == GL_NO_ERROR);
    // Buffer textures, several units at once
    DataBuffer tb(GL_TEXTURE_BUFFER, {1, 2, 3, 4});
    glBindTexture(GL_TEXTURE_BUFFER, t[3]), glTexBuffer(GL_TEXTURE_BUFFER, GL_R32I, tb.id);
    const GLuint sets[2] = {t[3], t[2]};
    glBindImageTextures(4, 2, sets);
    glGetIntegerIndexedvEXT(GL_IMAGE_BINDING_LAYERED, 5, &v); CHECK(v == 1 && take_err() == GL_NO_ERROR);
    glGetIntegerIndexedvEXT(GL_IMAGE_BINDING_FORMAT, 4, &v); CHECK(v == GL_R32I);
    CHECK_ERR(glBindImageTextures(31, 2, sets), GL_INVALID_OPERATION);
    const GLuint bp = program(kPointVs, V15 IMAGES "#extension GL_ARB_shader_image_size : require\n"
        "layout(r32i) uniform iimageBuffer b; out vec4 o; void main() { o = vec4(imageAtomicAnd(b, 2, 1), imageSize(b), imageLoad(b, 9).x, 1); imageStore(b, 0, ivec4(-9)); }", "p");
    glUseProgram(bp), glUniform1i(glGetUniformLocation(bp, "b"), 4), draw_point(), rt.read();
    CHECK(o[0] == 3 && o[1] == 4 && o[2] == 0 && (tb.get() == std::vector<uint32_t>{uint32_t(-9), 2, 1, 4}));
    glUseProgram(0), glDeleteProgram(p), glDeleteProgram(bp), glDeleteTextures(4, t);
    glGetIntegerIndexedvEXT(GL_IMAGE_BINDING_NAME, 0, &v); CHECK(v == 0 && take_err() == GL_NO_ERROR);
    const struct { GLenum fmt, pname; GLint want; } q[] = {{GL_RGBA8, GL_IMAGE_TEXEL_SIZE, 32}, {GL_RGBA8, GL_IMAGE_COMPATIBILITY_CLASS, GL_IMAGE_CLASS_4_X_8},
        {GL_R11F_G11F_B10F, GL_IMAGE_COMPATIBILITY_CLASS, GL_IMAGE_CLASS_11_11_10}, {GL_RG16F, GL_IMAGE_COMPATIBILITY_CLASS, GL_IMAGE_CLASS_2_X_16},
        {GL_RGB8, GL_SHADER_IMAGE_LOAD, GL_NONE}, {GL_R32UI, GL_SHADER_IMAGE_ATOMIC, GL_FULL_SUPPORT}, {GL_R32F, GL_SHADER_IMAGE_ATOMIC, GL_NONE}};
    for (const auto& e : q) { glGetInternalformativ(GL_TEXTURE_2D, e.fmt, e.pname, 1, &v); CHECK(v == e.want); }

    // Tests before the shader: hidden fragments do not store
    for (int early = 0; early < 2; ++early) {
        const std::string fs = std::string(V15 IMAGES SSBO) + (early ? "layout(early_fragment_tests) in;\n" : "") + "buffer B { uint n; }; void main() { atomicAdd(n, 1u); }";
        const GLuint ep = program(kPointVs, fs.c_str(), "p");
        DataBuffer n(GL_SHADER_STORAGE_BUFFER, {0});
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, n.id);
        glBindFramebuffer(GL_FRAMEBUFFER, 0), glEnable(GL_DEPTH_TEST), glDepthFunc(GL_NEVER), glUseProgram(ep), draw_point();
        glDisable(GL_DEPTH_TEST), glDepthFunc(GL_LESS), glUseProgram(0), glDeleteProgram(ep);
        CHECK(n.get()[0] == (early ? 0u : 1u));
    }
}

// --- GL_ARB_compute_shader ------------------------------------------------------------------------------------------
void test_compute() {
    HwScope hw;
    CHECK(listed_ext("GL_ARB_compute_shader") == g_fmt_caps);
    if (!listed_ext("GL_ARB_compute_shader")) return;
    const auto clog = [](const char* s) { return compile_log(GL_COMPUTE_SHADER, s); };
    CHECK(clog(CS "layout(local_size_x = 0) in; void main() {}") != "" && clog(CS "layout(local_size_x = 2000) in; void main() {}") != "");
    CHECK(clog(CS "layout(local_size_x = 2) in; layout(local_size_x = 3) in; void main() {}") != "" && clog(CS "in vec4 a; layout(local_size_x = 1) in; void main() {}") != "");
    CHECK(clog(CS "layout(local_size_x = 1) in; shared int a = 1; void main() {}") != "" && clog(CS "layout(local_size_x = 1) in; void main() { discard; }") != "");
    CHECK(compile_log(GL_FRAGMENT_SHADER, CS "shared int a; void main() {}") != "");
    CHECK(link_log({{GL_COMPUTE_SHADER, CS "void main() {}"}}) != ""); // no local size
    CHECK(link_log({{GL_COMPUTE_SHADER, CS "layout(local_size_x = 1) in; void main() {}"}, {GL_VERTEX_SHADER, kPointVs}}) != "");
    GLint size[3] = {}, v = 0;
    const GLuint p = compute_program(CS SSBO
        "layout(local_size_x = 4, local_size_y = 2) in; shared uint sum, part[8]; uniform uint add[2]; uniform sampler2D tex;\n"
        "layout(std430) buffer Out { uint total[]; };\n"
        "void main() {\n"
        "    part[gl_LocalInvocationIndex] = gl_GlobalInvocationID.x + add[1]; if (gl_LocalInvocationIndex == 0u) sum = 0u;\n"
        "    barrier();\n"
        "    atomicAdd(sum, part[7u - gl_LocalInvocationIndex]);\n"
        "    barrier();\n"
        "    if (gl_LocalInvocationID == uvec3(3, 1, 0)) total[gl_WorkGroupID.y * gl_NumWorkGroups.x + gl_WorkGroupID.x] = sum + uint(texelFetch(tex, ivec2(0), 0).r * 255.0 + 0.5);\n"
        "}");
    glGetProgramiv(p, GL_COMPUTE_WORK_GROUP_SIZE, size); CHECK(size[0] == 4 && size[1] == 2 && size[2] == 1);
    CHECK(resource_prop(p, GL_SHADER_STORAGE_BLOCK, 0, GL_REFERENCED_BY_COMPUTE_SHADER) == 1 && resource_prop(p, GL_SHADER_STORAGE_BLOCK, 0, GL_REFERENCED_BY_VERTEX_SHADER) == 0);
    GLuint t;
    const uint8_t texel[4] = {50, 0, 0, 0};
    glGenTextures(1, &t), glBindTexture(GL_TEXTURE_2D, t), glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, texel);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
    glUseProgram(0);
    CHECK_ERR(glDispatchCompute(1, 1, 1), GL_INVALID_OPERATION);
    DataBuffer out(GL_SHADER_STORAGE_BUFFER, std::vector<uint32_t>(6, 1u)), ind(GL_DISPATCH_INDIRECT_BUFFER, {9, 3, 2, 1});
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, out.id);
    const GLuint add[2] = {1000, 2};
    glUseProgram(p), glUniform1uiv(glGetUniformLocation(p, "add"), 2, add);
    CHECK_ERR(glDispatchCompute(65536, 1, 1), GL_INVALID_VALUE);
    CHECK_ERR(glDrawArrays(GL_POINTS, 0, 1), GL_NO_ERROR); // no vertex shader: fixed function
    glDispatchCompute(3, 2, 0); CHECK(out.get()[0] == 1);
    const std::vector<uint32_t> want = {2 * 6 + 16 + 50, 2 * 22 + 16 + 50, 2 * 38 + 16 + 50, 2 * 6 + 16 + 50, 2 * 22 + 16 + 50, 2 * 38 + 16 + 50};
    glDispatchCompute(3, 2, 1), glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT); CHECK(out.get() == want);
    glBufferData(GL_SHADER_STORAGE_BUFFER, 24, nullptr, GL_DYNAMIC_COPY);
    CHECK_ERR(glDispatchComputeIndirect(2), GL_INVALID_VALUE);
    CHECK_ERR(glDispatchComputeIndirect(8), GL_INVALID_OPERATION);
    glDispatchComputeIndirect(4); CHECK(out.get() == want && take_err() == GL_NO_ERROR);
    glBindBuffer(GL_DISPATCH_INDIRECT_BUFFER, 0);
    CHECK_ERR(glDispatchComputeIndirect(0), GL_INVALID_OPERATION);
    glGetIntegerIndexedvEXT(GL_MAX_COMPUTE_WORK_GROUP_COUNT, 2, &v); CHECK(v >= 65535);
    CHECK_ERR(glGetIntegerIndexedvEXT(GL_MAX_COMPUTE_WORK_GROUP_SIZE, 3, &v), GL_INVALID_VALUE);

    // Draws use the buffer a dispatch wrote, and a program pipeline holds its own compute stage
    const GLuint wr = compute_program(CS SSBO IMAGES "layout(local_size_x = 1) in; buffer B { vec4 at; uint pad[4]; }; writeonly uniform image2D img;\n"
                                         "void main() { at = vec4(0, 0, 0, 1); imageStore(img, ivec2(0), vec4(0.25, 0.5, 0.75, 1)); }");
    DataBuffer vb(GL_ARRAY_BUFFER, std::vector<uint32_t>(8, 0x40000000u)); // 2.0: outside
    GLuint pp, vt;
    glProgramParameteri(wr, GL_PROGRAM_SEPARABLE, GL_TRUE), glLinkProgram(wr);
    glGenProgramPipelines(1, &pp), glUseProgramStages(pp, GL_COMPUTE_SHADER_BIT, wr);
    glGetProgramPipelineiv(pp, GL_COMPUTE_SHADER, &v); CHECK(GLuint(v) == wr && take_err() == GL_NO_ERROR);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, vb.id), glBindImageTexture(0, t, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA8);
    glUseProgram(0), glBindProgramPipeline(pp), glDispatchCompute(1, 1, 1), glBindProgramPipeline(0);
    CHECK(take_err() == GL_NO_ERROR);
    const GLuint d = program("#version 130\nin vec4 p; void main() { gl_Position = p; }", "#version 130\nuniform sampler2D s; out vec4 o; void main() { o = texture(s, vec2(0.5)); }", "p");
    glBindTexture(GL_TEXTURE_2D, t), glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glGenVertexArrays(1, &vt), glBindVertexArray(vt), glBindBuffer(GL_ARRAY_BUFFER, vb.id);
    glEnableVertexAttribArray(0), glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, 0, nullptr);
    FloatTarget rt(1, 1);
    glClear(GL_COLOR_BUFFER_BIT), glBindTexture(GL_TEXTURE_2D, t), glUseProgram(d), glDrawArrays(GL_POINTS, 0, 1), rt.read();
    const float* o = rt.at(0, 0);
    CHECK(o[0] > 0.24f && o[0] < 0.26f && o[2] > 0.74f && o[2] < 0.76f && o[3] == 1.0f);
    glBindVertexArray(0), glDeleteVertexArrays(1, &vt), glBindBuffer(GL_ARRAY_BUFFER, 0), glUseProgram(0), glDeleteProgramPipelines(1, &pp);
    // Program binaries keep all of it
    GLint len = 0;
    glGetProgramiv(p, GL_PROGRAM_BINARY_LENGTH, &len);
    std::vector<uint8_t> bin(size_t(len > 0 ? len : 1));
    GLenum fmt = 0;
    glGetProgramBinary(p, len, nullptr, &fmt, bin.data());
    const GLuint c = glCreateProgram();
    glProgramBinary(c, fmt, bin.data(), len), glGetProgramiv(c, GL_LINK_STATUS, &v); CHECK(v == 1);
    glBindTexture(GL_TEXTURE_2D, t), glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, texel);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, out.id), glUseProgram(c), glUniform1uiv(glGetUniformLocation(c, "add"), 2, add);
    glDispatchCompute(3, 2, 1); CHECK(out.get() == want && take_err() == GL_NO_ERROR);
    glUseProgram(0), glDeleteProgram(p), glDeleteProgram(c), glDeleteProgram(wr), glDeleteProgram(d), glDeleteTextures(1, &t);
}
