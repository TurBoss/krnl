// Pixels of the OpenGL 4 extensions: each one is tested where the driver announces it
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "GL/gl.h"
#include "gl4.h"
#include "gltest.h"

using namespace gltest;

namespace {

void texture_view() {
    GLuint t[2];
    static GLuint texel[2][8][8];
    for (int i = 0; i < 128; ++i) texel[i / 64][i / 8 % 8][i % 8] = static_cast<GLuint>(i | (255 - i) << 8 | 0x40u << 16 | 0xff000000u);
    glGenTextures(2, t), glBindTexture(GL_TEXTURE_2D_ARRAY, t[0]);
    glTexStorage3D(GL_TEXTURE_2D_ARRAY, 2, GL_RGBA8, 16, 16, 4);
    glTexSubImage3D(GL_TEXTURE_2D_ARRAY, 1, 0, 0, 1, 8, 8, 2, GL_RGBA, GL_UNSIGNED_BYTE, texel);
    // Layer 2 of level 1 as a two-dimensional texture of another format
    glTextureView(t[1], GL_TEXTURE_2D, t[0], GL_R32UI, 1, 1, 2, 1);
    glBindTexture(GL_TEXTURE_2D, t[1]), nearest(GL_TEXTURE_2D);
    const GLuint p = program(kVs, "#version 130\nuniform usampler2D t; out vec4 o; void main() { uint v = texelFetch(t, ivec2(gl_FragCoord.xy) / 4, 0).x;"
                                  " o = vec4(v & 255u, v >> 8 & 255u, v >> 16 & 255u, 0) / 255; }");
    glUseProgram(p), draw(), read();
    for (int y = 1; y < kN; y += 3)
        for (int x = 1; x < kN; x += 3) {
            const int v = 64 + y / 4 * 8 + x / 4;
            expect(x, y, static_cast<float>(v) / 255, static_cast<float>(255 - v) / 255, 64.0f / 255);
        }
    glDeleteTextures(2, t), glDeleteProgram(p);
}

// Halves that are NaN keep their bits from an integer texture through a float view to the client
void view_bits() {
    static const GLenum fmt[3][4] = {{GL_R16UI, GL_R16F, GL_RED_INTEGER, GL_RED}, {GL_RG16UI, GL_RG16F, GL_RG_INTEGER, GL_RG},
                                     {GL_RGBA16UI, GL_RGBA16F, GL_RGBA_INTEGER, GL_RGBA}};
    for (int k = 0; k < 3; ++k) {
        GLuint t[2];
        GLushort in[32], out[32] = {};
        for (int i = 0; i < 32; ++i) in[i] = static_cast<GLushort>(i % 3 ? 0x3c00 + i : (i & 1 ? 0xfe00 : 0x7e00) + i);
        glGenTextures(2, t), glBindTexture(GL_TEXTURE_2D, t[0]), glTexStorage2D(GL_TEXTURE_2D, 1, fmt[k][0], 8, 1);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 8, 1, fmt[k][2], GL_UNSIGNED_SHORT, in);
        glTextureView(t[1], GL_TEXTURE_2D, t[0], fmt[k][1], 0, 1, 0, 1), glBindTexture(GL_TEXTURE_2D, t[1]);
        glGetTexImage(GL_TEXTURE_2D, 0, fmt[k][3], GL_HALF_FLOAT, out);
        for (int i = 0; i < 8 << k; ++i) {
            if (in[i] == out[i]) continue;
            printf("  format %d value %d: %x, not %x\n", k, i, out[i], in[i]);
            g_ok = false;
        }
        glDeleteTextures(2, t);
    }
}

void copy_clear() {
    GLuint t[2];
    static GLfloat texel[4][16][16][4];
    for (int z = 0; z < 4; ++z)
        for (int i = 0; i < 256; ++i)
            texel[z][i / 16][i % 16][0] = static_cast<float>(i % 16) / 16, texel[z][i / 16][i % 16][1] = static_cast<float>(i / 16) / 16, texel[z][i / 16][i % 16][2] = static_cast<float>(z) / 4;
    glGenTextures(2, t);
    for (int i = 0; i < 2; ++i) {
        glBindTexture(GL_TEXTURE_2D_ARRAY, t[i]), nearest(GL_TEXTURE_2D_ARRAY);
        glTexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA16F, 16, 16, 4, 0, GL_RGBA, GL_FLOAT, i ? nullptr : texel);
    }
    const GLfloat v[4] = {0.5f, 0.25f, 1, 1};
    glClearTexImage(t[1], 0, GL_RGBA, GL_FLOAT, v);
    glCopyImageSubData(t[0], GL_TEXTURE_2D_ARRAY, 0, 2, 3, 1, t[1], GL_TEXTURE_2D_ARRAY, 0, 5, 6, 2, 7, 5, 2);
    glClearTexSubImage(t[1], 0, 7, 8, 3, 2, 2, 1, GL_RGBA, GL_FLOAT, nullptr);
    const GLuint p = program(kVs, "#version 130\n#extension GL_EXT_texture_array : enable\nuniform sampler2DArray t; out vec4 o;"
                                  " void main() { ivec2 c = ivec2(gl_FragCoord.xy); o = texelFetch(t, ivec3(c % 16, c.x / 16 + 2 * (c.y / 16)), 0); }");
    glUseProgram(p), draw(), read();
    for (int y = 0; y < kN; ++y)
        for (int x = 0; x < kN; ++x) {
            const int cx = x % 16, cy = y % 16, z = x / 16 + 2 * (y / 16);
            if (z == 3 && cx >= 7 && cx < 9 && cy >= 8 && cy < 10) expect(x, y, 0, 0, 0);
            else if (z >= 2 && cx >= 5 && cx < 12 && cy >= 6 && cy < 11) expect(x, y, static_cast<float>(cx - 3) / 16, static_cast<float>(cy - 3) / 16, static_cast<float>(z - 1) / 4);
            else expect(x, y, 0.5f, 0.25f, 1);
        }
    glDeleteTextures(2, t), glDeleteProgram(p);
}

// The sampler against the decoder of libGL; texelFetch would convert sRGB texels in any case
void bptc() {
    static const GLenum fmt[4] = {GL_COMPRESSED_RGBA_BPTC_UNORM, GL_COMPRESSED_SRGB_ALPHA_BPTC_UNORM, GL_COMPRESSED_RGB_BPTC_SIGNED_FLOAT, GL_COMPRESSED_RGB_BPTC_UNSIGNED_FLOAT};
    static GLfloat img[4][kN][kN][4], cpu[4][kN][kN][4];
    static GLubyte blocks[4 * kN * kN];
    const GLuint flat = program(kVs, "#version 130\nuniform sampler2D t; out vec4 o; void main() { o = textureLod(t, gl_FragCoord.xy / 32, 0.0); }");
    const GLuint deep = program(kVs, "#version 130\nuniform sampler3D t; out vec4 o; void main() { o = textureLod(t, vec3(gl_FragCoord.xy / 32, 0.625), 0.0); }");
    for (int f = 0; f < 4; ++f)
        for (int dim = 2; dim <= 3; ++dim) {
            const GLenum target = dim == 2 ? GL_TEXTURE_2D : GL_TEXTURE_3D;
            for (int z = 0; z < 4; ++z)
                for (int y = 0; y < kN; ++y)
                    for (int x = 0; x < kN; ++x) {
                        const float s = f >= 2 ? 6.0f : 1.0f, u = static_cast<float>((x * 5 + y * 3 + z * 7) % 64) / 63;
                        GLfloat* p = img[z][y][x];
                        p[0] = u * s, p[1] = (1 - u) * s, p[2] = (f == 2 ? -1.0f : 1.0f) * s * static_cast<float>(x / 4) / 8, p[3] = static_cast<float>(y / 4) / 8;
                    }
            GLuint t;
            glGenTextures(1, &t), glBindTexture(target, t), nearest(target);
            glTexParameteri(target, GL_TEXTURE_MAX_LEVEL, 0);
            if (dim == 2) glTexImage2D(target, 0, static_cast<GLint>(fmt[f]), kN, kN, 0, GL_RGBA, GL_FLOAT, img);
            else glTexImage3D(target, 0, static_cast<GLint>(fmt[f]), kN, kN, 4, 0, GL_RGBA, GL_FLOAT, img);
            if (f < 2) { // pseudo-random blocks, which use all modes; BC6H reserves some
                GLuint r = 12345;
                const int size = kN * kN * (dim == 2 ? 1 : 4);
                for (int i = 0; i < size; ++i) r = r * 1103515245u + 12345u, blocks[i] = static_cast<GLubyte>(i % 16 ? r >> 16 : 1u << (i / 16 % 8));
                if (dim == 2) glCompressedTexSubImage2D(target, 0, 0, 0, kN, kN, fmt[f], size, blocks);
                else glCompressedTexSubImage3D(target, 0, 0, 0, 0, kN, kN, 4, fmt[f], size, blocks);
            }
            glGetTexImage(target, 0, GL_RGBA, GL_FLOAT, cpu);
            if (f == 1) glTexParameteri(target, GL_TEXTURE_SRGB_DECODE_EXT, GL_SKIP_DECODE_EXT);
            glUseProgram(dim == 2 ? flat : deep), draw(), read();
            int bad = 0;
            for (int i = 0; i < kN * kN * 4; ++i) bad += !close(g_px[0][0][i], cpu[dim == 2 ? 0 : 2][0][0][i], f < 2 ? 0.003f : 0.02f);
            if (bad) printf("  format %x, %dD: %d values differ\n", fmt[f], dim, bad), g_ok = false;
            glDeleteTextures(1, &t);
        }
    glDeleteProgram(flat), glDeleteProgram(deep);
}

void separate() {
    const char* vs = "#version 150\n#extension GL_ARB_separate_shader_objects : require\n#extension GL_ARB_enhanced_layouts : require\n"
                     "out gl_PerVertex { vec4 gl_Position; };\nlayout(location = 2) out vec2 a; layout(location = 2, component = 2) out float b; uniform float s;\n"
                     "void main() { gl_Position = vec4(gl_VertexID == 1 ? 3 : -1, gl_VertexID == 2 ? 3 : -1, 0.5, 1); a = vec2(0.25, 0.5) * s; b = 0.75; }";
    const char* fs[2] = {"#version 150\n#extension GL_ARB_separate_shader_objects : require\n#extension GL_ARB_enhanced_layouts : require\n"
                         "layout(location = 2) in vec2 a; layout(location = 2, component = 2) in float b; uniform float s; out vec4 o; void main() { o = vec4(a, b, 1) * s; }",
                         "#version 150\n#extension GL_ARB_separate_shader_objects : require\nlayout(location = 2) in vec3 c; uniform float s; out vec4 o; void main() { o = vec4(c.zyx * s, 1); }"};
    GLuint pipe, p[3] = {glCreateShaderProgramv(GL_VERTEX_SHADER, 1, &vs), glCreateShaderProgramv(GL_FRAGMENT_SHADER, 1, &fs[0]), glCreateShaderProgramv(GL_FRAGMENT_SHADER, 1, &fs[1])};
    glGenProgramPipelines(1, &pipe);
    glUseProgramStages(pipe, GL_VERTEX_SHADER_BIT, p[0]), glProgramUniform1f(p[0], glGetUniformLocation(p[0], "s"), 0.5f);
    glUseProgram(0), glBindProgramPipeline(pipe);
    for (int i = 0; i < 2; ++i) {
        glUseProgramStages(pipe, GL_FRAGMENT_SHADER_BIT, p[1 + i]), glProgramUniform1f(p[1 + i], glGetUniformLocation(p[1 + i], "s"), i ? 1.0f : 0.5f);
        clear(), draw(), read();
        if (i) expect(9, 9, 0.75f, 0.25f, 0.125f);
        else expect(9, 9, 0.0625f, 0.125f, 0.375f);
    }
    glBindProgramPipeline(0), glDeleteProgramPipelines(1, &pipe);
    for (int i = 0; i < 3; ++i) glDeleteProgram(p[i]);
}

void draw_parameters() {
    // Four draws of one call, each fills a quarter
    const GLuint p = program("#version 150\n#extension GL_ARB_shader_draw_parameters : require\nflat out vec3 c;\n"
                             "void main() { int v = gl_VertexID - gl_BaseVertexARB, d = gl_DrawIDARB; vec2 q = vec2(d & 1, d >> 1) - 1;"
                             " gl_Position = vec4(q + vec2(v & 1, v >> 1), 0.5, 1); c = vec3(float(d) / 4, float(gl_BaseVertexARB) / 64, gl_BaseInstanceARB); }",
                             "#version 150\nflat in vec3 c; out vec4 o; void main() { o = vec4(c, 1); }");
    static const GLubyte idx[4] = {0, 1, 2, 3};
    static const GLsizei count[4] = {4, 4, 4, 4};
    static const GLint base[4] = {0, 16, 32, 48};
    GLuint eb;
    glGenBuffers(1, &eb), glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, eb), glBufferData(GL_ELEMENT_ARRAY_BUFFER, 4, idx, GL_STATIC_DRAW);
    const GLvoid* at[4] = {};
    glUseProgram(p), clear(), glMultiDrawElementsBaseVertex(GL_TRIANGLE_STRIP, count, GL_UNSIGNED_BYTE, at, 4, base), read();
    for (int d = 0; d < 4; ++d) expect(8 + 16 * (d & 1), 8 + 16 * (d >> 1), static_cast<float>(d) / 4, static_cast<float>(d) / 4, 0);
    glDeleteBuffers(1, &eb), glDeleteProgram(p);
}

void vertex_buffers() {
    // Persistent map: instances read the colours written since the last draw
    const GLuint p = program("#version 150\n#extension GL_ARB_explicit_attrib_location : require\nlayout(location = 0) in vec2 pos; layout(location = 3) in vec3 col; flat out vec3 c;\n"
                             "void main() { gl_Position = vec4(pos + vec2(gl_InstanceID & 1, gl_InstanceID >> 1), 0.5, 1); c = col; }",
                             "#version 150\nflat in vec3 c; out vec4 o; void main() { o = vec4(c, 1); }");
    static const GLfloat quad[8] = {-1, -1, 0, -1, -1, 0, 0, 0};
    GLuint b[2];
    glGenBuffers(2, b);
    glBindBuffer(GL_ARRAY_BUFFER, b[0]), glBufferData(GL_ARRAY_BUFFER, sizeof quad, quad, GL_STATIC_DRAW);
    glVertexAttribFormat(0, 2, GL_FLOAT, GL_FALSE, 0), glVertexAttribFormat(3, 3, GL_FLOAT, GL_FALSE, 4);
    glVertexAttribBinding(0, 5), glVertexAttribBinding(3, 6), glVertexBindingDivisor(6, 1);
    const GLbitfield flags = GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT | GL_MAP_COHERENT_BIT;
    const bool storage = has("GL_ARB_buffer_storage");
    GLfloat* m = nullptr;
    glBindBuffer(GL_ARRAY_BUFFER, b[1]);
    if (storage) {
        glBufferStorage(GL_ARRAY_BUFFER, 256, nullptr, flags);
        m = static_cast<GLfloat*>(glMapBufferRange(GL_ARRAY_BUFFER, 0, 256, flags));
        g_ok = g_ok && m;
    } else glBufferData(GL_ARRAY_BUFFER, 256, nullptr, GL_DYNAMIC_DRAW);
    const GLintptr off[2] = {0, 16};
    const GLsizei stride[2] = {8, 16};
    glBindVertexBuffers(5, 2, b, off, stride), glBindVertexBuffer(5, b[0], 0, 8);
    glEnableVertexAttribArray(0), glEnableVertexAttribArray(3), glUseProgram(p);
    for (int round = 0; round < 3; ++round) {
        GLfloat v[4][4];
        for (int i = 0; i < 16; ++i) v[i / 4][i % 4] = static_cast<float>((i * 7 + round * 5) % 16) / 16;
        if (m) memcpy(m + 4, v, sizeof v);
        else glBufferSubData(GL_ARRAY_BUFFER, 16, sizeof v, v);
        clear(), glDrawArraysInstanced(GL_TRIANGLE_STRIP, 0, 4, 4), read();
        for (int d = 0; d < 4; ++d) expect(8 + 16 * (d & 1), 8 + 16 * (d >> 1), v[d][1], v[d][2], v[d][3]);
    }
    if (m) glUnmapBuffer(GL_ARRAY_BUFFER);
    glDeleteBuffers(2, b), glDeleteProgram(p);
}

// Every face of four cubes in two levels, with comparisons and from a view of the cubes in the middle
void cube_arrays() {
    constexpr int kCubes = 4, kSize = 8, kFaces = kCubes * 6;
    static GLfloat texel[2][kFaces][kSize * kSize][4], depth[kFaces][kSize * kSize];
    for (int f = 0; f < kFaces; ++f)
        for (int i = 0; i < kSize * kSize; ++i) {
            for (int l = 0; l < 2; ++l) texel[l][f][i][0] = static_cast<float>(f % 6) / 8, texel[l][f][i][1] = static_cast<float>(f / 6) / 8, texel[l][f][i][2] = static_cast<float>(l + 1) / 4;
            depth[f][i] = static_cast<float>(f + 1) / 32;
        }
    const GLenum target = GL_TEXTURE_CUBE_MAP_ARRAY;
    GLuint t[2];
    glGenTextures(2, t);
    for (GLuint k = 0; k < 2; ++k) glActiveTexture(GL_TEXTURE0 + k), glBindTexture(target, t[k]), nearest(target);
    glTexImage3D(target, 0, GL_DEPTH_COMPONENT32F, kSize, kSize, kFaces, 0, GL_DEPTH_COMPONENT, GL_FLOAT, depth), glTexParameteri(target, GL_TEXTURE_MAX_LEVEL, 0);
    glTexParameteri(target, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_REF_TO_TEXTURE), glTexParameteri(target, GL_TEXTURE_COMPARE_FUNC, GL_LEQUAL);
    glActiveTexture(GL_TEXTURE0);
    for (int l = 0; l < 2; ++l) {
        glTexImage3D(target, l, GL_RGBA16F, kSize >> l, kSize >> l, kFaces, 0, GL_RGBA, GL_FLOAT, nullptr);
        for (int f = 0; f < kFaces; ++f) glTexSubImage3D(target, l, 0, 0, f, kSize >> l, kSize >> l, 1, GL_RGBA, GL_FLOAT, texel[l][f]);
    }
    glTexParameteri(target, GL_TEXTURE_MAX_LEVEL, 1), glTexParameteri(target, GL_TEXTURE_MIN_FILTER, GL_NEAREST_MIPMAP_NEAREST);
    // Faces from left to right, cubes from bottom to top, the directions are off the centres of the faces
    const GLuint p = program(kVs, "#version 150\n#extension GL_ARB_texture_cube_map_array : require\nuniform samplerCubeArray t; uniform samplerCubeArrayShadow s; uniform int mode; out vec4 o;\n"
                                  "void main() { ivec2 c = ivec2(gl_FragCoord.xy) / ivec2(5, 8); vec3 d = vec3(0.3, -0.2, 0.4); d[c.x / 2 % 3] = (c.x & 1) == 1 ? -2.0 : 2.0;\n"
                                  " vec4 at = vec4(d, c.y); float z = float(c.y * 6 + c.x + 1) / 32; vec3 no = vec3(0);\n"
                                  " if (mode < 2) o = textureLod(t, at, float(mode));\n"
                                  " else if (mode == 2) o = textureGrad(t, at, no, no);\n"
                                  " else if (mode == 3) o = vec4(texture(s, at, z - 0.01), texture(s, at, z + 0.01), 0.5, 1);\n"
                                  " else o = vec4(textureSize(t, 1), 1) / 8; }");
    glUseProgram(p), glUniform1i(glGetUniformLocation(p, "s"), 1);
    const GLint mode = glGetUniformLocation(p, "mode");
    const auto face = [](int f) { return f % 6 * 5 + 2; };
    for (int m = 0; m < 5; ++m) {
        glUniform1i(mode, m), clear(), draw(), read();
        for (int f = 0; f < kFaces; ++f) {
            const int y = f / 6 * 8 + 3;
            if (m == 3) expect(face(f), y, 1, 0, 0.5f);
            else if (m == 4) expect(face(f), y, 0.5f, 0.5f, 0.5f);
            else expect(face(f), y, static_cast<float>(f % 6) / 8, static_cast<float>(f / 6) / 8, m == 1 ? 0.5f : 0.25f);
        }
    }
    if (has("GL_ARB_texture_view")) { // cubes 1 and 2, the index is clamped to them
        GLuint v[2];
        glGenTextures(2, v), glBindTexture(target, v[0]), glTexStorage3D(target, 1, GL_RGBA16F, kSize, kSize, kFaces);
        glTexSubImage3D(target, 0, 0, 0, 0, kSize, kSize, kFaces, GL_RGBA, GL_FLOAT, texel[0]);
        glTextureView(v[1], target, v[0], GL_RGBA16F, 0, 1, 6, 12), glBindTexture(target, v[1]), nearest(target);
        glUniform1i(mode, 0), clear(), draw(), read();
        for (int f = 0; f < kFaces; ++f) expect(face(f), f / 6 * 8 + 3, static_cast<float>(f % 6) / 8, f < 6 ? 0.125f : 0.25f, 0.25f);
        glDeleteTextures(2, v);
    }
    glDeleteTextures(2, t), glDeleteProgram(p);
}

void feedback() {
    // Feedback objects: paused, resumed and drawn without a count
    const GLuint p = glCreateProgram();
    attach(p, GL_VERTEX_SHADER, "#version 150\nout vec2 at; void main() { at = vec2(gl_VertexID & 1, gl_VertexID >> 1) - 1; gl_Position = vec4(0); }");
    const char* names[1] = {"at"};
    glTransformFeedbackVaryings(p, 1, names, GL_INTERLEAVED_ATTRIBS), link(p);
    const GLuint q = program("#version 130\nin vec2 pos; void main() { gl_Position = vec4(pos, 0.5, 1); }", "#version 130\nout vec4 o; void main() { o = vec4(0.5, 1, 0.25, 1); }");
    GLuint b, fb;
    glGenBuffers(1, &b), glGenTransformFeedbacks(1, &fb), glBindTransformFeedback(GL_TRANSFORM_FEEDBACK, fb);
    glBindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER, 0, b), glBufferData(GL_TRANSFORM_FEEDBACK_BUFFER, 1024, nullptr, GL_DYNAMIC_COPY);
    glEnable(GL_RASTERIZER_DISCARD);
    glUseProgram(p), glBeginTransformFeedback(GL_POINTS), glDrawArrays(GL_POINTS, 0, 3);
    glPauseTransformFeedback(), glDrawArrays(GL_POINTS, 5, 9), glResumeTransformFeedback();
    glDrawArrays(GL_POINTS, 1, 3), glEndTransformFeedback();
    glDisable(GL_RASTERIZER_DISCARD);
    glBindTransformFeedback(GL_TRANSFORM_FEEDBACK, 0);
    const GLuint loc = static_cast<GLuint>(glGetAttribLocation(q, "pos"));
    glBindBuffer(GL_ARRAY_BUFFER, b), glVertexAttribPointer(loc, 2, GL_FLOAT, GL_FALSE, 0, nullptr), glEnableVertexAttribArray(loc);
    glUseProgram(q), clear(), glDrawTransformFeedback(GL_TRIANGLES, fb), read();
    expect(3, 3, 0.5f, 1, 0.25f), expect(12, 12, 0.5f, 1, 0.25f), expect(20, 5, 0, 0, 0), expect(5, 20, 0, 0, 0);
    glDeleteTransformFeedbacks(1, &fb), glDeleteBuffers(1, &b), glDeleteProgram(p), glDeleteProgram(q);
}

void sample_shading(GLuint fb) {
    GLint max = 0;
    glGetIntegerv(GL_MAX_SAMPLES, &max);
    if (max < 2) return;
    GLuint ms, rb;
    glGenFramebuffers(1, &ms), glBindFramebuffer(GL_FRAMEBUFFER, ms);
    glGenRenderbuffers(1, &rb), glBindRenderbuffer(GL_RENDERBUFFER, rb), glRenderbufferStorageMultisample(GL_RENDERBUFFER, max < 4 ? max : 4, GL_RGBA16F, kN, kN);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, rb);
    GLint n = 0;
    glGetIntegerv(GL_SAMPLES, &n);
    // Samples of different colours, and one left out by the mask
    const GLuint p = program(kVs, "#version 130\n#extension GL_ARB_sample_shading : require\nuniform int skip; out vec4 o;\n"
                                  "void main() { o = vec4(gl_SampleID, gl_SamplePosition.x, 1, 1); gl_SampleMask[0] = gl_SampleID == skip ? 0 : -1; }");
    float mean = 0, sum = 0;
    for (GLint i = 0; i < n; ++i) {
        GLfloat v[2];
        glGetMultisamplefv(GL_SAMPLE_POSITION, static_cast<GLuint>(i), v), mean += v[0] / static_cast<float>(n), sum += static_cast<float>(i) / static_cast<float>(n);
    }
    glUseProgram(p);
    for (int k = 0; k < 2; ++k) {
        glBindFramebuffer(GL_FRAMEBUFFER, ms), glUniform1i(glGetUniformLocation(p, "skip"), k ? n - 1 : -1);
        clear(), draw();
        glBindFramebuffer(GL_READ_FRAMEBUFFER, ms), glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fb);
        glBlitFramebuffer(0, 0, kN, kN, 0, 0, kN, kN, GL_COLOR_BUFFER_BIT, GL_NEAREST);
        glBindFramebuffer(GL_FRAMEBUFFER, fb), read();
        if (k) g_ok = g_ok && close(g_px[7][7][2], 1 - 1 / static_cast<float>(n), 0.01f) && close(g_px[7][7][0], sum - static_cast<float>(n - 1) / static_cast<float>(n), 0.01f);
        else expect(7, 7, sum, mean, 1, 0.01f);
    }
    glDeleteFramebuffers(1, &ms), glDeleteRenderbuffers(1, &rb), glDeleteProgram(p);
}

void viewports(GLuint fb) {
    // One triangle of the geometry shader per viewport, the last one cut by its own scissor
    const GLuint p = program(kVs, "#version 150\nflat in vec3 c; out vec4 o; void main() { o = vec4(c, 1); }",
                             "#version 150\n#extension GL_ARB_viewport_array : require\nlayout(triangles) in; layout(triangle_strip, max_vertices = 12) out; flat out vec3 c;\n"
                             "void main() { for (int v = 0; v < 4; ++v) { for (int i = 0; i < 3; ++i) { gl_ViewportIndex = v; c = vec3(float(v + 1) / 4, 0.5, gl_in[i].gl_Position.z); gl_Position = gl_in[i].gl_Position; EmitVertex(); } EndPrimitive(); } }");
    for (int v = 0; v < 4; ++v)
        glViewportIndexedf(static_cast<GLuint>(v), static_cast<float>(16 * (v & 1)), static_cast<float>(16 * (v >> 1)), 16, 16);
    glScissorIndexed(3, 16, 16, 8, 16), glEnableIndexedEXT(GL_SCISSOR_TEST, 3);
    glUseProgram(p), clear(), draw(), read();
    expect(8, 8, 0.25f, 0.5f, 0.5f), expect(24, 8, 0.5f, 0.5f, 0.5f), expect(8, 24, 0.75f, 0.5f, 0.5f), expect(20, 24, 1, 0.5f, 0.5f), expect(28, 24, 0, 0, 0);
    glDisableIndexedEXT(GL_SCISSOR_TEST, 3), glViewport(0, 0, kN, kN), glDeleteProgram(p);
    if (!has("GL_ARB_fragment_layer_viewport")) return;
    // The fragment shader reads the layer that it draws to
    GLuint t, lf;
    glGenTextures(1, &t), glBindTexture(GL_TEXTURE_2D_ARRAY, t), glTexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA16F, kN, kN, 3, 0, GL_RGBA, GL_FLOAT, nullptr), nearest(GL_TEXTURE_2D_ARRAY);
    glGenFramebuffers(1, &lf), glBindFramebuffer(GL_FRAMEBUFFER, lf), glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, t, 0);
    const GLuint l = program(kVs, "#version 150\n#extension GL_ARB_fragment_layer_viewport : require\nout vec4 o; void main() { o = vec4(float(gl_Layer) / 4, float(gl_ViewportIndex) / 4, 1, 1); }",
                             "#version 150\n#extension GL_ARB_viewport_array : require\nlayout(triangles) in; layout(triangle_strip, max_vertices = 9) out;\n"
                             "void main() { for (int v = 0; v < 3; ++v) { for (int i = 0; i < 3; ++i) { gl_Layer = v; gl_ViewportIndex = 2 - v; gl_Position = gl_in[i].gl_Position; EmitVertex(); } EndPrimitive(); } }");
    glUseProgram(l), clear(), draw();
    for (int i = 0; i < 3; ++i) {
        glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, t, 0, i), read();
        expect(13, 21, static_cast<float>(i) / 4, static_cast<float>(2 - i) / 4, 1);
    }
    glBindFramebuffer(GL_FRAMEBUFFER, fb), glDeleteFramebuffers(1, &lf), glDeleteTextures(1, &t), glDeleteProgram(l);
}

// State created, filled and read without a binding
void direct_state() {
    static GLfloat texel[8][8][4];
    for (int i = 0; i < 64; ++i) texel[i / 8][i % 8][0] = static_cast<float>(i) / 64, texel[i / 8][i % 8][1] = 1, texel[i / 8][i % 8][2] = 0.5f;
    GLuint t, f, u;
    glCreateTextures(GL_TEXTURE_2D, 1, &t), glTextureStorage2D(t, 1, GL_RGBA16F, 8, 8), glTextureSubImage2D(t, 0, 0, 0, 8, 8, GL_RGBA, GL_FLOAT, texel);
    glCreateFramebuffers(1, &f), glNamedFramebufferTexture(f, GL_COLOR_ATTACHMENT0, t, 0);
    const GLfloat v[4] = {0.25f, 0.5f, 0.75f, 1};
    glCreateBuffers(1, &u), glNamedBufferData(u, 16, v, GL_STATIC_DRAW), glBindBuffersBase(GL_UNIFORM_BUFFER, 0, 1, &u);
    const GLuint p = program(kVs, "#version 150\nlayout(std140) uniform B { vec4 v; }; uniform sampler2D t; out vec4 o;\n"
                                  "void main() { ivec2 c = ivec2(gl_FragCoord.xy); o = c.y < 16 ? texelFetch(t, c / 4, 0) : v; }");
    glBindTextureUnit(0, t), glUseProgram(p), clear(), draw(), read();
    for (int x = 1; x < kN; x += 4) expect(x, 9, static_cast<float>(16 + x / 4) / 64, 1, 0.5f);
    expect(9, 20, 0.25f, 0.5f, 0.75f);
    glDeleteTextures(1, &t), glDeleteFramebuffers(1, &f), glDeleteBuffers(1, &u), glDeleteProgram(p);
}

} // namespace

void gl4_tests(void (*check)(const char* name, bool ok)) {
    GLint major = 0, minor = 0;
    glGetIntegerv(GL_MAJOR_VERSION, &major), glGetIntegerv(GL_MINOR_VERSION, &minor);
    if (major * 10 + minor < 32) return;
    GLint vp[4];
    glGetIntegerv(GL_VIEWPORT, vp);
    GLuint vao, fb, tex;
    auto run = [&](const char* name, auto&& test) {
        if (!has(name)) return;
        g_ok = true;
        glGenVertexArrays(1, &vao), glBindVertexArray(vao);
        glGenTextures(1, &tex), glBindTexture(GL_TEXTURE_2D, tex), glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, kN, kN, 0, GL_RGBA, GL_FLOAT, nullptr);
        glGenFramebuffers(1, &fb), glBindFramebuffer(GL_FRAMEBUFFER, fb), glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
        glViewport(0, 0, kN, kN);
        test();
        if (const GLenum e = glGetError()) printf("  error %x\n", e), g_ok = false;
        glUseProgram(0), glBindFramebuffer(GL_FRAMEBUFFER, 0), glBindVertexArray(0);
        glDeleteFramebuffers(1, &fb), glDeleteTextures(1, &tex), glDeleteVertexArrays(1, &vao);
        check(name, g_ok);
    };
    glPushAttrib(GL_ALL_ATTRIB_BITS);
    glDisable(GL_DEPTH_TEST), glDisable(GL_SCISSOR_TEST), glDisable(GL_BLEND), glDisable(GL_CULL_FACE), glDisable(GL_STENCIL_TEST);
    while (glGetError()) {}
    run("GL_ARB_texture_view", [] { texture_view(), view_bits(); });
    run("GL_ARB_copy_image", copy_clear);
    run("GL_ARB_texture_compression_bptc", bptc);
    run("GL_ARB_enhanced_layouts", separate);
    run("GL_ARB_shader_draw_parameters", draw_parameters);
    run("GL_ARB_vertex_attrib_binding", vertex_buffers);
    run("GL_ARB_transform_feedback2", feedback);
    run("GL_ARB_texture_cube_map_array", cube_arrays);
    run("GL_ARB_sample_shading", [&] { sample_shading(fb); });
    run("GL_ARB_viewport_array", [&] { viewports(fb); });
    run("GL_ARB_direct_state_access", direct_state);
    glPopAttrib();
    glViewport(vp[0], vp[1], vp[2], vp[3]);
}
