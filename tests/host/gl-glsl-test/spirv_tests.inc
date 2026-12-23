// GL_ARB_gl_spirv: the same GLSL through the own front end and as modules of glslang has to draw and store the same,
// the calls and their errors, programs of modules in pipelines and binaries, and damaged modules. Included by
// gl_glsl_test.cc inside its namespace
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

using Words = std::vector<uint32_t>;

const char* stage_name(GLenum t) {
    return t == GL_VERTEX_SHADER ? "vert" : t == GL_TESS_CONTROL_SHADER ? "tesc" : t == GL_TESS_EVALUATION_SHADER ? "tese" : t == GL_GEOMETRY_SHADER ? "geom" : t == GL_FRAGMENT_SHADER ? "frag" : "comp";
}

// Module of glslang, kept in objs/host/bin/spv under a hash of the text
Words module_of(GLenum type, const std::string& src, bool small = false) {
    uint64_t h = 1469598103934665603ull;
    for (char c : src) h = (h ^ uint8_t(c)) * 1099511628211ull;
    char name[128];
    std::snprintf(name, sizeof name, "objs/host/bin/spv/%016llx%s.%s", static_cast<unsigned long long>(h), small ? "-Os" : "", stage_name(type));
    const std::string out = std::string(name) + ".spv";
    FILE* f = std::fopen(out.c_str(), "rb");
    if (!f) {
        if (std::system("mkdir -p objs/host/bin/spv")) return {};
        f = std::fopen(name, "w"), std::fwrite(src.data(), 1, src.size(), f), std::fclose(f);
        const std::string cmd = std::string("glslangValidator tests/host/gl-glsl-test/limits.conf -G --target-env opengl ") + (small ? "-Os -g0 " : "") + "-o " + out + " " + name + " > " + name + ".log 2>&1";
        if (std::system(cmd.c_str())) std::printf("glslang refuses %s\n", name), (void)std::system((std::string("cat ") + name + ".log").c_str());
        f = std::fopen(out.c_str(), "rb");
        if (!f) return {};
    }
    Words w;
    for (uint32_t v; std::fread(&v, 4, 1, f) == 1;) w.push_back(v);
    return std::fclose(f), w;
}

struct Spec { std::vector<GLuint> id, value; };

GLuint module_shader(GLenum type, const Words& w, const Spec& sp = {}, const char* entry = "main", bool expect = true) {
    const GLuint s = glCreateShader(type);
    glShaderBinary(1, &s, GL_SHADER_BINARY_FORMAT_SPIR_V, w.data(), GLsizei(w.size() * 4));
    CHECK(take_err() == GL_NO_ERROR);
    glSpecializeShader(s, entry, GLuint(sp.id.size()), sp.id.data(), sp.value.data());
    CHECK(take_err() == GL_NO_ERROR);
    GLint ok = 0, is = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok), glGetShaderiv(s, GL_SPIR_V_BINARY, &is);
    char log[512] = "";
    if (!ok) glGetShaderInfoLog(s, sizeof log, nullptr, log);
    if (bool(ok) != expect) std::printf("  %s: status %d, %s", stage_name(type), ok, log);
    CHECK(bool(ok) == expect && is == 1 && (ok || log[0]));
    return s;
}

struct Stage1 { GLenum type; std::string src; };
enum Via { kText, kModule, kSmall };

GLuint linked_of(const std::vector<Stage1>& st, Via via, const Spec& sp = {}, bool separable = false, bool expect = true) {
    const GLuint p = glCreateProgram();
    for (const Stage1& x : st) {
        const GLuint s = via == kText ? shader(x.type, x.src.c_str()) : module_shader(x.type, module_of(x.type, x.src, via == kSmall), sp);
        glAttachShader(p, s), glDeleteShader(s);
    }
    glProgramParameteri(p, GL_PROGRAM_SEPARABLE, separable);
    glLinkProgram(p);
    char log[512] = "";
    const bool ok = prog_int(p, GL_LINK_STATUS);
    if (!ok) glGetProgramInfoLog(p, sizeof log, nullptr, log);
    if (ok != expect) std::printf("  link %d (%d): %s\n", ok, via, log);
    CHECK(ok == expect);
    return p;
}

#define V460 "#version 460\n"
#define OUTB "layout(std430, binding = 7) buffer Out { vec4 o[16]; uvec4 u[16]; };\n"
constexpr const char* kPassVs = V460 "layout(location = 0) in vec4 pos; void main() { gl_Position = pos; }";

// Everything a draw or dispatch leaves: storage, captured data, counters and the window
struct Scene {
    std::vector<Stage1> st;
    std::function<void(GLuint)> set = {};
    GLenum mode = GL_TRIANGLES;
    GLsizei verts = 3;
    bool xfb = false;
    GLenum prims = GL_TRIANGLES;
    std::function<void()> draw = {};
};

Words run_scene(const char* what, GLuint p, const Scene& sc) {
    DataBuffer out(GL_SHADER_STORAGE_BUFFER, Words(128)), rec(GL_TRANSFORM_FEEDBACK_BUFFER, Words(512)), rec1(GL_TRANSFORM_FEEDBACK_BUFFER, Words(512)), cnt(GL_ATOMIC_COUNTER_BUFFER, Words{5, 6, 7, 8, 9, 10, 11, 12});
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 7, out.id), glBindBufferBase(GL_ATOMIC_COUNTER_BUFFER, 1, cnt.id);
    glUseProgram(p);
    if (sc.set) sc.set(p);
    const GLenum e = take_err();
    if (e) std::printf("  %s: error %x while setting state\n", what, e);
    CHECK(e == GL_NO_ERROR);
    Words all;
    if (sc.st[0].type == GL_COMPUTE_SHADER) {
        glDispatchCompute(2, 1, 1), glMemoryBarrier(GL_ALL_BARRIER_BITS);
    } else {
        constexpr float kTri[] = {-1, -1, 0, 1, 3, -1, 0, 1, -1, 3, 0, 1, 0.5f, 0.5f, 0.25f, 1};
        GLuint vb;
        glGenBuffers(1, &vb), glBindBuffer(GL_ARRAY_BUFFER, vb), glBufferData(GL_ARRAY_BUFFER, sizeof kTri, kTri, GL_STATIC_DRAW);
        glEnableVertexAttribArray(0), glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, 0, nullptr);
        clear(0, 0, 0.25f, 1);
        if (sc.xfb) glBindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER, 0, rec.id), glBindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER, 1, rec1.id), glBeginTransformFeedback(sc.prims);
        if (sc.draw) sc.draw();
        else glDrawArrays(sc.mode, 0, sc.verts);
        if (sc.xfb) glEndTransformFeedback(), glBindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER, 0, 0), glBindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER, 1, 0);
        glDisableVertexAttribArray(0), glDeleteBuffers(1, &vb);
        for (uint32_t y = 0; y < kH; y += 3)
            for (uint32_t x = 0; x < kW; x += 3) all.push_back(pixel(x, y));
    }
    const GLenum e2 = take_err();
    if (e2) std::printf("  %s: error %x of the draw\n", what, e2);
    CHECK(e2 == GL_NO_ERROR);
    for (DataBuffer* b : {&out, &rec, &rec1, &cnt})
        for (uint32_t v : b->get()) all.push_back(v);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 7, 0), glBindBufferBase(GL_ATOMIC_COUNTER_BUFFER, 1, 0), glUseProgram(0);
    return all;
}

// Bits of floats may differ in the last places, as the two front ends put operations together in their own ways
bool same_word(uint32_t a, uint32_t b) {
    if (a == b) return true;
    float x, y;
    std::memcpy(&x, &a, 4), std::memcpy(&y, &b, 4);
    if (std::isfinite(x) && std::isfinite(y) && std::fabs(x) > 1e-6f && std::fabs(x) < 1e6f) return std::fabs(x - y) <= 1e-5f * std::fabs(x) + 1e-6f;
    return std::isfinite(x) && std::isfinite(y) && std::fabs(x) < 1e6f && std::fabs(y) < 1e6f && std::fabs(x - y) < 1e-6f && std::fabs(x) + std::fabs(y) > 1e-30f;
}

void compare(const char* what, const Scene& sc, const std::vector<Stage1>* text = nullptr) {
    Words want;
    for (Via via : {kText, kModule, kSmall}) {
        const GLuint p = linked_of(via == kText && text ? *text : sc.st, via);
        if (!prog_int(p, GL_LINK_STATUS)) { std::printf("  %s: no program (%d)\n", what, via), glDeleteProgram(p); continue; }
        const Words got = run_scene(what, p, sc);
        if (via == kText) {
            want = got;
            size_t set = 0;
            for (uint32_t v : want) set += v != 0;
            CHECK(set > 40);
        } else {
            size_t bad = got.size() != want.size();
            for (size_t i = 0; i < got.size() && i < want.size(); ++i)
                if (!same_word(got[i], want[i]) && ++bad <= 6) std::printf("  %s (%d): word %zu is %08x instead of %08x\n", what, via, i, got[i], want[i]);
            CHECK(!bad);
            // And once more from a binary of the program
            GLenum fmt = 0;
            const std::vector<uint8_t> bin = program_bytes(p, fmt);
            const GLuint q = glCreateProgram();
            glProgramBinary(q, fmt, bin.data(), GLsizei(bin.size()));
            CHECK(prog_int(q, GL_LINK_STATUS) && program_bytes(q, fmt) == bin);
            CHECK(run_scene(what, q, sc) == got);
            glDeleteProgram(q);
        }
        glDeleteProgram(p);
    }
    CHECK(take_err() == GL_NO_ERROR);
}

void test_spirv_scenes() {
    auto f1 = [](GLint l, float v) { glUniform1f(l, v); };
    compare("uniforms", {{{GL_VERTEX_SHADER, kPassVs}, {GL_FRAGMENT_SHADER, V460
        "struct S { vec2 a; mat2x3 m; int i[3]; }; layout(location = 2) uniform S s[2]; layout(location = 20) uniform float f = 0.75; layout(location = 21) uniform bool b[2]; layout(location = 30) uniform dvec3 d;\n"
        "layout(location = 31) uniform uvec2 w; layout(location = 40) uniform mat4 m4[2];\n" OUTB
        "layout(location = 0) out vec4 c;\n"
        "void main() { c = vec4(s[1].a, f, 1); int k = int(gl_FragCoord.x) & 1; o[0] = vec4(s[k].m[1], s[0].i[2]); o[1 + k] = vec4(b[k] ? 1 : 2, float(d.z), vec2(w)); o[3] = m4[1] * vec4(1, 2, 3, 4) + vec4(s[1 - k].i[k]); }"}},
        [&](GLuint prog) {
            const float m[12] = {1, 2, 3, 4, 5, 6, 4, 4, 4, 4, 5, 6};
            const GLint i[3] = {7, 8, 9};
            GLfloat big[32];
            for (int k = 0; k < 32; ++k) big[k] = float(k);
            const GLint l0 = 2, l1 = 2 + 5; // a, m, i[3] take five locations
            glUniform2f(l0, 0.25f, 0.5f), glUniform2f(l1, 0.5f, 1.0f), glUniformMatrix2x3fv(l0 + 1, 1, GL_FALSE, m), glUniformMatrix2x3fv(l1 + 1, 1, GL_FALSE, m + 6), glUniform1iv(l0 + 2, 3, i), glUniform1i(l1 + 2, 8), glUniform1i(l1 + 3, 8);
            glUniform1i(22, 1), glUniform3d(30, 1, 2, 3.5), glUniform2ui(31, 77, 99), glUniformMatrix4fv(40, 2, GL_FALSE, big);
            GLfloat v = 0;
            glGetUniformfv(prog, 20, &v);
            CHECK(v == 0.75f);
        }});
    compare("default block in two stages", {{{GL_VERTEX_SHADER, V460 "layout(location = 0) in vec4 pos; layout(location = 5) uniform vec4 t[3]; layout(location = 1) uniform float x; layout(location = 0) out vec4 v; void main() { gl_Position = pos; v = t[1] * x; }"},
        {GL_FRAGMENT_SHADER, V460 "layout(location = 5) uniform vec4 t[3]; layout(location = 9) uniform float y; layout(location = 0) in vec4 v; layout(location = 0) out vec4 c; void main() { c = v + t[int(gl_FragCoord.y) % 3] * y; }"}},
        [&](GLuint) { const float t[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0.5f, 0, 0, 1}; glUniform4fv(5, 3, t), f1(1, 0.5f), f1(9, 0.25f); }});
    DataBuffer ub(GL_UNIFORM_BUFFER, Words(256)), sb(GL_SHADER_STORAGE_BUFFER, Words(256));
    {
        std::vector<float> v(256);
        for (int i = 0; i < 256; ++i) v[size_t(i)] = float(i) * 0.5f;
        glBindBuffer(GL_UNIFORM_BUFFER, ub.id), glBufferData(GL_UNIFORM_BUFFER, 1024, v.data(), GL_STATIC_DRAW);
    }
    const auto blocks = [&](GLuint) {
        Words v(256);
        for (uint32_t i = 0; i < 256; ++i) v[i] = i;
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, sb.id), glBufferData(GL_SHADER_STORAGE_BUFFER, 1024, v.data(), GL_DYNAMIC_COPY);
        for (GLuint k = 0; k < 3; ++k) glBindBufferRange(GL_UNIFORM_BUFFER, 2 + k, ub.id, GLintptr(k * 256), 256);
        glBindBufferRange(GL_SHADER_STORAGE_BUFFER, 0, sb.id, 0, 256), glBindBufferRange(GL_SHADER_STORAGE_BUFFER, 1, sb.id, 256, 512);
    };
    compare("blocks", {{{GL_VERTEX_SHADER, V460 "layout(location = 0) in vec4 pos; layout(std140, binding = 2) uniform A { mat3 m; layout(row_major) mat2x4 r; float f[3]; } a[3]; layout(location = 0) out vec4 v; void main() { gl_Position = pos; v = vec4(a[1].m[2], a[2].r[1].y) * 0.002; }"},
        {GL_FRAGMENT_SHADER, V460 "layout(std140, binding = 2) uniform A { mat3 m; layout(row_major) mat2x4 r; float f[3]; } a[3];\n"
         "struct E { uvec3 a; uint b; mat2 m; }; layout(std430, binding = 0) buffer S { uint n; E e[]; } s; layout(std430, binding = 1) buffer T { uint t[]; } t; layout(location = 0) in vec4 v; layout(location = 0) out vec4 c;\n" OUTB
         "void main() { c = v; int k = int(gl_FragCoord.x) % 3; o[k] = vec4(a[2 - k].f[k], a[k].r * vec2(1, 2)); u[0] = uvec4(s.e.length(), t.t.length(), s.e[1].a.y, s.e[1].b); o[5] = vec4(s.e[0].m[1], a[k].m[1].xy - a[k].m[1].xy);\n"
         "  atomicAdd(t.t[3], 2u); atomicMax(t.t[4], 900u); if (gl_FragCoord.x < 1 && gl_FragCoord.y < 1) u[1].x = atomicExchange(t.t[5], 44u), u[1].y = atomicCompSwap(t.t[6], 70u, 5u); }"}}, blocks});
    compare("varyings", {{{GL_VERTEX_SHADER, V460 "layout(location = 0) in vec4 pos; layout(location = 0) out vec2 a; layout(location = 0, component = 2) out vec2 b; layout(location = 1) flat out ivec3 i; layout(location = 2) out mat3x2 m; layout(location = 5) out vec4 arr[2];\n"
         "struct T { vec3 x; float y[2]; }; layout(location = 8) out T t; layout(location = 12) out Blk { vec4 p; layout(location = 13, component = 1) vec2 q; } bl; layout(location = 15) flat out dvec3 d; layout(location = 17) noperspective out float np; layout(location = 18) out vec4 wide;\n"
         "void main() { gl_Position = pos * vec4(2, 2, 2, 2); a = pos.xy; b = pos.yx * 2; i = ivec3(gl_VertexID, -5, 6); m = mat3x2(pos.x, 1, 2, 3, 4, pos.y); arr[0] = pos; arr[1] = pos.wzyx; t.x = vec3(pos.x, 5, 6); t.y[0] = 7; t.y[1] = pos.y;\n"
         "  bl.p = pos * 3; bl.q = pos.xy * 5; d = dvec3(1, 2, pos.x); np = pos.x; wide = pos + 1; }"},
        {GL_FRAGMENT_SHADER, V460 "layout(location = 0) in vec2 a; layout(location = 0, component = 2) in vec2 b; layout(location = 1) flat in ivec3 i; layout(location = 2) in mat3x2 m; layout(location = 5) in vec4 arr[2];\n"
         "struct T { vec3 x; float y[2]; }; layout(location = 8) in T t; layout(location = 12) in Blk { vec4 p; layout(location = 13, component = 1) vec2 q; } bl; layout(location = 15) flat in dvec3 d; layout(location = 17) noperspective in float np; layout(location = 18) centroid in vec4 wide; layout(location = 0) out vec4 c;\n" OUTB
         "void main() { c = vec4(a, b) * 0.5 + 0.25; if (ivec2(gl_FragCoord) == ivec2(20, 30)) { o[0] = vec4(a, b); u[0].xyz = uvec3(i); o[1] = vec4(m[0], m[2]); o[2] = arr[int(a.x > 9)]; o[3] = arr[1]; o[4] = vec4(t.x, t.y[0]); o[5].x = t.y[1]; o[6] = bl.p; o[7].xy = bl.q; o[8].xyz = vec3(d); o[9].x = np; o[9].yzw = wide.xyz; } }"}}});
    compare("captured", {{{GL_VERTEX_SHADER, V460 "layout(location = 0) in vec4 pos; layout(xfb_buffer = 0, xfb_stride = 48) out; layout(location = 0, xfb_offset = 16) out vec4 a; layout(location = 1, xfb_offset = 4) out float f; layout(location = 2, xfb_buffer = 1, xfb_offset = 8) out vec2 g[2];\n"
         "layout(location = 5, xfb_buffer = 1, xfb_offset = 24) out B { vec3 x; int i; } b; layout(xfb_buffer = 0, xfb_offset = 32) out gl_PerVertex { vec4 gl_Position; }; layout(location = 9, xfb_buffer = 1, xfb_offset = 40) flat out dvec2 d;\n"
         "void main() { gl_Position = pos; a = pos * 2; f = float(gl_VertexID + gl_InstanceID); g[0] = pos.xy; g[1] = pos.yx + 1; b.x = pos.xyz + 5; b.i = -gl_VertexID; d = dvec2(pos.xy) / 3; }"},
        {GL_FRAGMENT_SHADER, V460 "layout(location = 0) in vec4 a; layout(location = 0) out vec4 c; void main() { c = a; }"}}, {}, GL_TRIANGLES, 3, true});
    compare("geometry", {{{GL_VERTEX_SHADER, V460 "layout(location = 0) in vec4 pos; out gl_PerVertex { vec4 gl_Position; float gl_PointSize; }; layout(location = 3) out V { vec4 c; } v[2]; void main() { gl_Position = pos; gl_PointSize = 2; v[0].c = pos; v[1].c = vec4(gl_VertexID); }"},
        {GL_GEOMETRY_SHADER, V460 "layout(triangles, invocations = 2) in; layout(triangle_strip, max_vertices = 6) out; in gl_PerVertex { vec4 gl_Position; float gl_PointSize; } gl_in[]; layout(location = 3) in V { vec4 c; } v[][2]; layout(location = 0) out vec3 o; layout(location = 1) flat out int p;\n"
         "layout(xfb_buffer = 0, xfb_offset = 0, location = 2) out vec4 x;\n"
         "void main() { for (int i = 0; i < gl_in.length(); ++i) { gl_Position = gl_in[i].gl_Position * vec4(0.5, 0.5, 1, 1) + vec4(gl_InvocationID * 0.5 - 0.25); o = v[i][1].c.xyz * 0.5; p = gl_PrimitiveIDIn + 3; x = v[i][0].c + gl_in[i].gl_PointSize; gl_PrimitiveID = gl_InvocationID; EmitVertex(); } EndPrimitive(); }"},
        {GL_FRAGMENT_SHADER, V460 "layout(location = 0) in vec3 i; layout(location = 1) flat in int p; layout(location = 0) out vec4 c; void main() { c = vec4(i.xy, p * 0.25, gl_PrimitiveID * 0.5); }"}}, {}, GL_TRIANGLES, 3, true});
    compare("streams", {{{GL_VERTEX_SHADER, kPassVs}, {GL_GEOMETRY_SHADER, V460 "layout(points) in; layout(points, max_vertices = 4) out; layout(stream = 0, xfb_buffer = 0, xfb_offset = 0, location = 0) out vec4 a; layout(stream = 1, xfb_buffer = 1, xfb_offset = 4, xfb_stride = 16, location = 1) out vec2 b;\n"
         "void main() { a = gl_in[0].gl_Position; EmitStreamVertex(0); EndStreamPrimitive(0); for (int i = 0; i < 2; ++i) { b = vec2(i, 9 + gl_in[0].gl_Position.x); EmitStreamVertex(1); EndStreamPrimitive(1); } }"}}, {}, GL_POINTS, 4, true, GL_POINTS});
    compare("tessellation", {{{GL_VERTEX_SHADER, V460 "layout(location = 0) in vec4 pos; layout(location = 0) out vec4 a; void main() { gl_Position = pos; a = pos * 0.5 + 0.25; }"},
        {GL_TESS_CONTROL_SHADER, V460 "layout(vertices = 3) out; layout(location = 0) in vec4 a[]; layout(location = 0) out vec4 b[]; layout(location = 4) patch out vec4 p[2]; layout(location = 7) patch out P { float q; } pb; layout(location = 1) uniform float lv;\n"
         "void main() { gl_out[gl_InvocationID].gl_Position = gl_in[gl_InvocationID].gl_Position; b[gl_InvocationID] = a[gl_InvocationID]; barrier(); if (gl_InvocationID == 0) { p[0] = b[1]; p[1] = b[2]; pb.q = 0.5; gl_TessLevelOuter[0] = lv; gl_TessLevelOuter[1] = 2; gl_TessLevelOuter[2] = 3; gl_TessLevelInner[0] = 3; } }"},
        {GL_TESS_EVALUATION_SHADER, V460 "layout(triangles, fractional_odd_spacing, cw) in; layout(location = 0) in vec4 b[]; layout(location = 4) patch in vec4 p[2]; layout(location = 7) patch in P { float q; } pb; layout(location = 0) out vec4 c; layout(xfb_buffer = 0, xfb_offset = 0, location = 1) out vec4 x;\n"
         "void main() { gl_Position = gl_in[0].gl_Position * gl_TessCoord.x + gl_in[1].gl_Position * gl_TessCoord.y + gl_in[2].gl_Position * gl_TessCoord.z; c = b[0] * gl_TessCoord.x + p[0] * gl_TessCoord.y + p[1] * gl_TessCoord.z; c.b = pb.q; x = vec4(gl_TessCoord.xy, gl_TessLevelOuter[2], gl_PatchVerticesIn); }"},
        {GL_FRAGMENT_SHADER, V460 "layout(location = 0) in vec4 a; layout(location = 0) out vec4 c; void main() { c = gl_FrontFacing ? a : a.grba; }"}}, [&](GLuint) { glPatchParameteri(GL_PATCH_VERTICES, 3), f1(1, 4.5f); }, GL_PATCHES, 3, true});
    GLuint tx[8];
    glGenTextures(8, tx);
    std::vector<uint8_t> tex(size_t{16} * 16 * 4 * 6);
    for (size_t i = 0; i < tex.size(); ++i) tex[i] = uint8_t(i * 37 + i / 64 * 11);
    const auto unit = [&](GLuint u, GLenum t, int k) { glActiveTexture(GL_TEXTURE0 + u), glBindTexture(t, tx[k]); };
    unit(3, GL_TEXTURE_2D, 0), glTexStorage2D(GL_TEXTURE_2D, 5, GL_RGBA8, 16, 16), glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 16, 16, GL_RGBA, GL_UNSIGNED_BYTE, tex.data()), glGenerateMipmap(GL_TEXTURE_2D);
    unit(4, GL_TEXTURE_2D, 1), glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, 8, 8), glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 8, 8, GL_RGBA, GL_UNSIGNED_BYTE, tex.data() + 99), glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    unit(5, GL_TEXTURE_2D_ARRAY, 2), glTexStorage3D(GL_TEXTURE_2D_ARRAY, 1, GL_RGBA8, 8, 8, 3), glTexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, 0, 0, 0, 8, 8, 3, GL_RGBA, GL_UNSIGNED_BYTE, tex.data()), glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    unit(6, GL_TEXTURE_CUBE_MAP, 3), glTexStorage2D(GL_TEXTURE_CUBE_MAP, 1, GL_RGBA8, 4, 4), glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    for (GLenum f = 0; f < 6; ++f) glTexSubImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X + f, 0, 0, 0, 4, 4, GL_RGBA, GL_UNSIGNED_BYTE, tex.data() + f * 70);
    std::vector<float> dep(64);
    for (size_t i = 0; i < 64; ++i) dep[i] = float(i) / 64;
    unit(7, GL_TEXTURE_2D, 4), glTexStorage2D(GL_TEXTURE_2D, 1, GL_DEPTH_COMPONENT32F, 8, 8), glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 8, 8, GL_DEPTH_COMPONENT, GL_FLOAT, dep.data());
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR), glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_REF_TO_TEXTURE);
    unit(8, GL_TEXTURE_2D, 5), glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA32UI, 4, 4), glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 4, 4, GL_RGBA_INTEGER, GL_UNSIGNED_INT, tex.data()), glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST), glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    unit(9, GL_TEXTURE_BUFFER, 6), glTexBuffer(GL_TEXTURE_BUFFER, GL_RGBA32F, ub.id);
    CHECK(take_err() == GL_NO_ERROR);
    compare("textures", {{{GL_VERTEX_SHADER, V460 "layout(location = 0) in vec4 pos; layout(binding = 3) uniform sampler2D vt; layout(location = 0) out vec2 v; layout(location = 1) out vec4 w; void main() { gl_Position = pos; v = pos.xy * 0.5 + 0.5; w = textureLod(vt, vec2(0.3), 1.0); }"},
        {GL_FRAGMENT_SHADER, V460 "layout(binding = 3) uniform sampler2D t[2]; layout(binding = 5) uniform sampler2DArray a; layout(binding = 6) uniform samplerCube q; layout(binding = 7) uniform sampler2DShadow s; layout(binding = 8) uniform usampler2D i; layout(binding = 9) uniform samplerBuffer b;\n"
         "layout(location = 0) in vec2 v; layout(location = 1) in vec4 w; layout(location = 0) out vec4 c;\n" OUTB
         "void main() { c = texture(t[0], v) * 0.5 + texture(t[1], v * 2.0) * 0.25 + texture(a, vec3(v, 2)) * 0.25; c.a = texture(s, vec3(v, 0.5)); vec4 q0 = texture(q, vec3(v - 0.7, 0.4)), q1 = textureOffset(t[0], v, ivec2(1, -2)), q6 = textureProj(t[0], vec4(v, 5, 2)), qa = texture(t[0], v, 1.5); vec2 ql = textureQueryLod(t[0], v); if (ivec2(gl_FragCoord) == ivec2(9, 33)) {\n"
         "  o[0] = q0; o[1] = q1; o[2] = textureGrad(t[0], v, vec2(0.2, 0), vec2(0, 0.2)); o[3] = texelFetch(t[0], ivec2(3, 1), 2); o[4] = textureGather(t[0], v, 2); o[5] = texelFetch(b, 7); o[6] = q6; o[7] = textureGather(s, v, 0.4);\n"
         "  u[0] = texelFetch(i, ivec2(2, 3), 0); u[1] = uvec4(textureSize(t[0], 1), textureSize(a, 0).z, textureQueryLevels(t[0])); u[2] = uvec4(textureSize(b), textureSize(q, 0), 0); o[8] = vec4(ql, textureLod(s, vec3(v, 0.3), 0.0), 0); o[9] = w; o[10] = qa; } }"}}});
    unit(0, GL_TEXTURE_2D, 7), glTexStorage2D(GL_TEXTURE_2D, 1, GL_R32UI, 8, 8);
    const auto image = [&](GLuint) {
        const Words z(64, 3u);
        glActiveTexture(GL_TEXTURE0), glBindTexture(GL_TEXTURE_2D, tx[7]), glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 8, 8, GL_RED_INTEGER, GL_UNSIGNED_INT, z.data());
        glBindImageTexture(2, tx[7], 0, GL_FALSE, 0, GL_READ_WRITE, GL_R32UI), glBindImageTexture(3, tx[1], 0, GL_FALSE, 0, GL_READ_WRITE, GL_RGBA8);
    };
    compare("compute", {{{GL_COMPUTE_SHADER, V460 "layout(local_size_x = 4, local_size_y = 2) in; layout(r32ui, binding = 2) uniform uimage2D im; layout(rgba8, binding = 3) uniform image2D col; shared uint sh[8]; shared vec3 sv; layout(binding = 1, offset = 8) uniform atomic_uint hits[2]; layout(binding = 1, offset = 4) uniform atomic_uint one;\n" OUTB
         "void main() { uint l = gl_LocalInvocationIndex; sh[l] = gl_GlobalInvocationID.x * 10u + gl_LocalInvocationID.y; if (l == 2u) sv = vec3(gl_WorkGroupID); barrier(); u[gl_WorkGroupID.x * 8u + l] = uvec4(sh[7u - l], uint(sv.x), gl_NumWorkGroups.x, gl_WorkGroupSize.y);\n"
         "  imageStore(im, ivec2(gl_GlobalInvocationID.xy), uvec4(l)); memoryBarrierImage(); imageAtomicAdd(im, ivec2(7, 7), 2u); o[l] = imageLoad(col, ivec2(l, 1)); atomicCounterIncrement(hits[l & 1u]); atomicCounterAdd(one, 3u); o[8].xy = vec2(imageSize(im)); }"}}, image});
    compare("counters and images in fragments", {{{GL_VERTEX_SHADER, kPassVs}, {GL_FRAGMENT_SHADER, V460 "layout(early_fragment_tests) in; layout(binding = 1, offset = 12) uniform atomic_uint n; layout(binding = 1, offset = 0) uniform atomic_uint m; layout(r32ui, binding = 2) coherent uniform uimage2D im; layout(location = 0) out vec4 c;\n" OUTB
         "void main() { if (gl_FragCoord.x > 10 && gl_FragCoord.x < 20) atomicCounterIncrement(n); if (gl_FragCoord.y < 2) atomicCounterDecrement(m); imageAtomicMax(im, ivec2(gl_FragCoord.xy) / 8, uint(gl_FragCoord.x)); c = vec4(imageLoad(im, ivec2(0)).x > 0u ? 1 : 0, 1, 0, 1); u[0].xy = uvec2(imageSize(im)); }"}}, image});
    compare("fragment built-ins", {{{GL_VERTEX_SHADER, V460 "layout(location = 0) in vec4 pos; layout(location = 0) out vec4 v; void main() { gl_Position = pos; v = pos * 0.4 + 0.3; }"}, {GL_FRAGMENT_SHADER, V460
         "layout(origin_upper_left, pixel_center_integer) in vec4 gl_FragCoord; layout(depth_greater) out float gl_FragDepth; layout(location = 0) in vec4 v; layout(location = 0) out vec4 c;\n" OUTB
         "void main() { vec4 dv = vec4(dFdx(v.x), dFdy(v.y), dFdyFine(v.y), dFdxCoarse(v.x)); float fw = fwidth(v.x); if (int(gl_FragCoord.x + gl_FragCoord.y) % 7 == 0) discard; c = vec4(gl_FragCoord.xy / 64, gl_FrontFacing ? 0.5 : 0, fw * 16); gl_FragDepth = 0.6; if (ivec2(gl_FragCoord) == ivec2(5, 6)) { o[0] = gl_FragCoord; o[1] = dv; o[2] = interpolateAtOffset(v, vec2(0.25, 0.375)); o[3] = interpolateAtCentroid(v); o[4] = interpolateAtSample(v, 0);\n"
         "  u[0] = uvec4(gl_PrimitiveID, gl_SampleID, gl_SampleMaskIn[0], gl_HelperInvocation); o[5] = vec4(gl_SamplePosition, 0, 0); } gl_SampleMask[0] = int(gl_FragCoord.x) & 1; }"}}});
    compare("draw parameters", {{{GL_VERTEX_SHADER, V460 "layout(location = 0) in vec4 pos;\n" OUTB "void main() { gl_Position = pos; gl_PointSize = 8; u[gl_VertexID & 7] = uvec4(gl_VertexID, gl_InstanceID, gl_BaseVertex, gl_BaseInstance); u[8 + gl_DrawID].x = 9u + gl_DrawID; }"},
        {GL_FRAGMENT_SHADER, V460 "layout(location = 0) out vec4 c; void main() { c = vec4(gl_PointCoord, 0.5, 1); }"}}, {}, GL_POINTS, 4, false, GL_POINTS, [] {
            constexpr uint16_t kIdx[] = {0, 1, 2, 3};
            glEnable(GL_PROGRAM_POINT_SIZE);
            GLuint ib;
            glGenBuffers(1, &ib), glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ib), glBufferData(GL_ELEMENT_ARRAY_BUFFER, 8, kIdx, GL_STATIC_DRAW);
            glDrawArrays(GL_POINTS, 1, 3), glDrawElementsInstancedBaseVertexBaseInstance(GL_POINTS, 2, GL_UNSIGNED_SHORT, nullptr, 2, 2, 5);
            const GLint first[2] = {0, 2};
            const GLsizei count[2] = {1, 1};
            glMultiDrawArrays(GL_POINTS, first, count, 2);
            glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0), glDeleteBuffers(1, &ib), glDisable(GL_PROGRAM_POINT_SIZE);
        }});
    compare("clip and cull distances", {{{GL_VERTEX_SHADER, V460 "layout(location = 0) in vec4 pos; out gl_PerVertex { vec4 gl_Position; float gl_ClipDistance[2]; float gl_CullDistance[1]; }; void main() { gl_Position = pos; gl_ClipDistance[0] = pos.x + 0.5; gl_ClipDistance[1] = 0.6 - pos.y; gl_CullDistance[0] = 1; }"},
        {GL_FRAGMENT_SHADER, V460 "layout(location = 0) out vec4 c; in float gl_ClipDistance[2]; in float gl_CullDistance[1]; void main() { c = vec4(gl_ClipDistance[0], gl_ClipDistance[1], gl_CullDistance[0], 1); }"}}, [](GLuint) { glEnable(GL_CLIP_DISTANCE0), glEnable(GL_CLIP_DISTANCE0 + 1); }});
    glDisable(GL_CLIP_DISTANCE0), glDisable(GL_CLIP_DISTANCE0 + 1);
    compare("functions, loops and arithmetic", {{{GL_VERTEX_SHADER, kPassVs}, {GL_FRAGMENT_SHADER, V460 "layout(location = 0) out vec4 c; const int n = 5; layout(location = 3) uniform int lim;\n" OUTB
         "float f(inout vec3 v, out int k, int d) { k = d; for (int i = 0; i < n; ++i) { if (i == 3) continue; v[i % 3] += float(i); if (v.x > 20) break; } switch (d) { case 1: return 1; case 2: k += 4; default: return v.z; } }\n"
         "void main() { vec3 a = gl_FragCoord.xyz; int k; float r = f(a, k, int(gl_FragCoord.y) % 4); c = vec4(fract(a / 7), r / 32); mat3 m = mat3(1, 2, 3, 0, 1, 4, 5, 6, 0); uint h, l; if (ivec2(gl_FragCoord) == ivec2(5, 6)) { o[0] = vec4(inverse(m) * vec3(1, 2, 3), determinant(m)); umulExtended(0x80000001u, 6u, h, l); u[0] = uvec4(h, l, bitfieldExtract(0xabcdu, 4, 8), findMSB(77));\n"
         "  o[1] = unpackUnorm4x8(packSnorm4x8(vec4(0.5, -0.5, 1, 0))); int e; o[2].x = frexp(10.0, e); o[2].y = float(e); o[2].z = ldexp(0.3, 4); o[2].w = float(k); double dd = sqrt(2.0lf); u[1].xy = unpackDouble2x32(dd * 3.0lf); o[3] = vec4(refract(vec3(0, 0, -1), normalize(vec3(1, 1, 3)), 0.7), smoothstep(0.0, 2.0, 0.7)); o[4] = vec4(anyInvocation(true) ? 1 : 0, lim, 0, 0); while (k < lim) k += 3; o[5].x = float(k); } }"}},
        [](GLuint) { glUniform1i(3, 17); }});
    {   // Two colours at one location, and several targets
        const std::vector<Stage1> st = {{GL_VERTEX_SHADER, kPassVs}, {GL_FRAGMENT_SHADER, V460 "layout(location = 0, index = 0) out vec4 a; layout(location = 0, index = 1) out vec4 b; void main() { a = vec4(1, 0.5, 0, 1); b = vec4(0.25, 0.5, 1, 1); }"}};
        compare("dual source", {st, [](GLuint) { glEnable(GL_BLEND), glBlendFunc(GL_SRC1_COLOR, GL_ONE_MINUS_SRC1_COLOR); }});
        glDisable(GL_BLEND), glBlendFunc(GL_ONE, GL_ZERO);
    }
    glActiveTexture(GL_TEXTURE0), glDeleteTextures(8, tx);
    for (GLuint k = 0; k < 3; ++k) glBindBufferBase(GL_UNIFORM_BUFFER, 2 + k, 0);
    for (GLuint k = 0; k < 2; ++k) glBindBufferBase(GL_SHADER_STORAGE_BUFFER, k, 0);
    CHECK(take_err() == GL_NO_ERROR);
}

void test_spirv_api() {
    GLint v = -1, n = 0, fmts[4] = {-1, -1, -1, -1};
    glGetIntegerv(GL_NUM_SHADER_BINARY_FORMATS, &v), glGetIntegerv(GL_SHADER_BINARY_FORMATS, fmts), glGetIntegerv(GL_NUM_SPIR_V_EXTENSIONS, &n);
    CHECK(v == 1 && fmts[0] == GL_SHADER_BINARY_FORMAT_SPIR_V && fmts[1] == -1 && n >= 2);
    bool draw = false, sbuf = false;
    for (GLint i = 0; i < n; ++i) {
        const std::string e = reinterpret_cast<const char*>(glGetStringi(GL_SPIR_V_EXTENSIONS, GLuint(i)));
        draw |= e == "SPV_KHR_shader_draw_parameters", sbuf |= e == "SPV_KHR_storage_buffer_storage_class";
    }
    CHECK(draw && sbuf && take_err() == GL_NO_ERROR);
    CHECK(!glGetStringi(GL_SPIR_V_EXTENSIONS, GLuint(n)) && take_err() == GL_INVALID_VALUE);
    CHECK(listed_ext("GL_ARB_gl_spirv") && listed_ext("GL_ARB_spirv_extensions"));
    const char* fsrc = V460 "layout(constant_id = 3) const float r = 0.25; layout(constant_id = 9) const bool g = false; layout(constant_id = 10) const int b = 1; layout(location = 0) out vec4 c; void main() { c = vec4(r, g ? 1.0 : 0.0, b * 0.25, 1); }";
    const Words vm = module_of(GL_VERTEX_SHADER, kPassVs), fm = module_of(GL_FRAGMENT_SHADER, fsrc);
    const GLsizei fb = GLsizei(fm.size() * 4);
    const GLuint s = glCreateShader(GL_FRAGMENT_SHADER), vs = glCreateShader(GL_VERTEX_SHADER), p = glCreateProgram();
    auto get = [](GLuint sh, GLenum e) { GLint x = -5; glGetShaderiv(sh, e, &x); return x; };
    constexpr GLenum kF = GL_SHADER_BINARY_FORMAT_SPIR_V;
    CHECK_ERR(glShaderBinary(-1, &s, kF, fm.data(), fb), GL_INVALID_VALUE);
    CHECK_ERR(glShaderBinary(1, &s, kF, fm.data(), -4), GL_INVALID_VALUE);
    CHECK_ERR(glShaderBinary(1, &s, 0x9999, fm.data(), fb), GL_INVALID_ENUM);
    CHECK_ERR(glShaderBinary(1, &s, kF, fm.data(), fb - 1), GL_INVALID_VALUE);
    CHECK_ERR(glShaderBinary(1, &s, kF, fm.data(), 16), GL_INVALID_VALUE);
    CHECK_ERR(glShaderBinary(1, &s, kF, fm.data(), 0), GL_INVALID_VALUE);
    CHECK_ERR(glShaderBinary(1, &s, kF, fm.data() + 1, fb - 4), GL_INVALID_VALUE);
    const GLuint bad = 99999;
    CHECK_ERR(glShaderBinary(1, &bad, kF, fm.data(), fb), GL_INVALID_VALUE);
    CHECK_ERR(glShaderBinary(1, &p, kF, fm.data(), fb), GL_INVALID_OPERATION);
    CHECK(get(s, GL_SPIR_V_BINARY) == 0);
    CHECK_ERR(glSpecializeShader(s, "main", 0, nullptr, nullptr), GL_INVALID_OPERATION);
    // It replaces source and status
    const char* plain = V460 "layout(location = 0) out vec4 c; void main() { c = vec4(1); }";
    glShaderSource(s, 1, &plain, nullptr), glCompileShader(s);
    CHECK(get(s, GL_COMPILE_STATUS) == 1 && get(s, GL_SHADER_SOURCE_LENGTH) > 1);
    CHECK_ERR(glShaderBinary(1, &s, kF, fm.data(), fb), GL_NO_ERROR);
    CHECK(get(s, GL_COMPILE_STATUS) == 0 && get(s, GL_SHADER_SOURCE_LENGTH) == 0 && get(s, GL_SPIR_V_BINARY) == 1 && get(s, GL_INFO_LOG_LENGTH) == 0);
    CHECK_ERR(glCompileShader(s), GL_INVALID_OPERATION);
    CHECK_ERR(glSpecializeShader(99999, "main", 0, nullptr, nullptr), GL_INVALID_VALUE);
    CHECK_ERR(glSpecializeShader(p, "main", 0, nullptr, nullptr), GL_INVALID_OPERATION);
    CHECK_ERR(glSpecializeShader(s, "mai", 0, nullptr, nullptr), GL_INVALID_VALUE);
    CHECK_ERR(glSpecializeShader(s, "mainx", 0, nullptr, nullptr), GL_INVALID_VALUE);
    const GLuint id[3] = {3, 9, 10}, no[2] = {3, 4}, val[3] = {0x3f800000u, 1, 3};
    CHECK_ERR(glSpecializeShader(s, "main", 2, no, val), GL_INVALID_VALUE);
    CHECK(get(s, GL_COMPILE_STATUS) == 0);
    // An entry point of another stage
    glShaderBinary(1, &vs, kF, fm.data(), fb);
    CHECK_ERR(glSpecializeShader(vs, "main", 0, nullptr, nullptr), GL_INVALID_OPERATION);
    CHECK_ERR(glSpecializeShader(s, "main", 3, id, val), GL_NO_ERROR);
    CHECK(get(s, GL_COMPILE_STATUS) == 1);
    CHECK_ERR(glSpecializeShader(s, "main", 0, nullptr, nullptr), GL_INVALID_OPERATION);
    // Unspecialized shaders do not link
    glAttachShader(p, s), glAttachShader(p, vs), glLinkProgram(p);
    CHECK(prog_int(p, GL_LINK_STATUS) == 0);
    std::vector<uint8_t> odd(vm.size() * 4 + 1); // not aligned
    std::memcpy(&odd[1], vm.data(), vm.size() * 4);
    glShaderBinary(1, &vs, kF, &odd[1], GLsizei(vm.size() * 4)), glSpecializeShader(vs, "main", 0, nullptr, nullptr), glLinkProgram(p);
    CHECK(prog_int(p, GL_LINK_STATUS) == 1 && take_err() == GL_NO_ERROR);
    const auto draws = [&](GLuint prog, uint32_t want) {
        constexpr float kTri[] = {-1, -1, 3, -1, -1, 3};
        clear(0, 0, 0, 0), glUseProgram(prog), glEnableVertexAttribArray(0), glBindBuffer(GL_ARRAY_BUFFER, 0), glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, kTri);
        glDrawArrays(GL_TRIANGLES, 0, 3), glDisableVertexAttribArray(0), glUseProgram(0);
        CHECK_PX(30, 30, want);
        CHECK(take_err() == GL_NO_ERROR);
    };
    draws(p, 0xffffffbfu);
    // A shader object used again, in the other byte order, with the defaults
    Words swapped(fm);
    for (uint32_t& w : swapped) w = __builtin_bswap32(w);
    glShaderBinary(1, &s, kF, swapped.data(), fb), glSpecializeShader(s, "main", 0, nullptr, nullptr), glLinkProgram(p);
    CHECK(prog_int(p, GL_LINK_STATUS) == 1);
    draws(p, 0xff400040u);
    // With GLSL: not in one program, and source takes the module's place
    const char* vsrc = kPassVs;
    glShaderSource(vs, 1, &vsrc, nullptr);
    CHECK(get(vs, GL_SPIR_V_BINARY) == 0);
    glCompileShader(vs), glLinkProgram(p);
    CHECK(get(vs, GL_COMPILE_STATUS) == 1 && prog_int(p, GL_LINK_STATUS) == 0 && prog_int(p, GL_INFO_LOG_LENGTH) > 1);
    glShaderBinary(1, &vs, kF, vm.data(), GLsizei(vm.size() * 4)), glSpecializeShader(vs, "main", 0, nullptr, nullptr), glLinkProgram(p);
    CHECK(prog_int(p, GL_LINK_STATUS) == 1);
    // Two of one type
    const GLuint f2 = module_shader(GL_FRAGMENT_SHADER, fm);
    glAttachShader(p, f2), glLinkProgram(p);
    CHECK(prog_int(p, GL_LINK_STATUS) == 0);
    glDeleteProgram(p), glDeleteShader(s), glDeleteShader(vs), glDeleteShader(f2);
    // One module with entry points of two stages for two shaders in one call
    Words both;
    CHECK(!std::system("spirv-as --target-env opengl4.5 --preserve-numeric-ids -o objs/host/bin/spv/two.spv tests/host/gl-glsl-test/two.spvasm"));
    if (FILE* f = std::fopen("objs/host/bin/spv/two.spv", "rb")) {
        for (uint32_t w; std::fread(&w, 4, 1, f) == 1;) both.push_back(w);
        std::fclose(f);
    }
    GLuint pair[3] = {glCreateShader(GL_VERTEX_SHADER), glCreateShader(GL_FRAGMENT_SHADER), glCreateShader(GL_FRAGMENT_SHADER)};
    const GLuint q = glCreateProgram();
    glShaderBinary(3, pair, kF, both.data(), GLsizei(both.size() * 4));
    glSpecializeShader(pair[0], "vmain", 0, nullptr, nullptr), glSpecializeShader(pair[1], "red", 0, nullptr, nullptr), glSpecializeShader(pair[2], "green", 0, nullptr, nullptr);
    CHECK(take_err() == GL_NO_ERROR && get(pair[0], GL_COMPILE_STATUS) && get(pair[1], GL_COMPILE_STATUS) && get(pair[2], GL_COMPILE_STATUS));
    glAttachShader(q, pair[0]), glAttachShader(q, pair[1]), glLinkProgram(q), draws(q, 0xffff0000u);
    glDetachShader(q, pair[1]), glAttachShader(q, pair[2]), glLinkProgram(q), draws(q, 0xff00ff00u);
    glDeleteProgram(q);
    for (GLuint x : pair) glDeleteShader(x);
}

void test_spirv_queries() {
    const std::vector<Stage1> st = {{GL_VERTEX_SHADER, V460 "layout(location = 2) in vec4 pos; layout(location = 4) in mat2 m; layout(location = 0) out vec4 v; void main() { gl_Position = pos; v = m[1].xyxy; }"},
        {GL_FRAGMENT_SHADER, V460 "layout(location = 0) in vec4 v; layout(location = 3) uniform vec4 a[4]; layout(location = 12) uniform float b; layout(binding = 5) uniform sampler2D t[2]; layout(std140, binding = 1) uniform U { vec4 x; mat3 y[2]; } u[2]; layout(std430, binding = 2) buffer S { int n; vec2 z[]; } s;\n"
         "layout(binding = 1, offset = 8) uniform atomic_uint ac; layout(location = 1) out vec4 c; void main() { c = v + a[2] * b + texture(t[1], v.xy) + texture(t[0], v.xy) + u[0].x + u[1].y[1][2].xxxx + s.z[3].xyxy; s.n = int(atomicCounterIncrement(ac)); }"}};
    const GLuint p = linked_of(st, kModule);
    CHECK(prog_int(p, GL_ACTIVE_UNIFORMS) > 4 && prog_int(p, GL_ACTIVE_UNIFORM_MAX_LENGTH) == 1 && prog_int(p, GL_ACTIVE_ATTRIBUTES) == 4 && prog_int(p, GL_ACTIVE_ATTRIBUTE_MAX_LENGTH) == 1);
    CHECK(prog_int(p, GL_ACTIVE_UNIFORM_BLOCKS) == 2 && prog_int(p, GL_ACTIVE_UNIFORM_BLOCK_MAX_NAME_LENGTH) == 1);
    for (GLint i = 0; i < prog_int(p, GL_ACTIVE_UNIFORMS); ++i) {
        char nm[8] = "xxxxxxx";
        GLsizei len = 9;
        GLint size = 0;
        GLenum type = 0;
        glGetActiveUniform(p, GLuint(i), 8, &len, &size, &type, nm);
        CHECK(!nm[0] && !len && size && type);
        nm[0] = 'x', len = 9, glGetActiveUniformName(p, GLuint(i), 8, &len, nm);
        CHECK(!nm[0] && !len);
        nm[0] = 'x', len = 9, glGetProgramResourceName(p, GL_UNIFORM, GLuint(i), 8, &len, nm);
        CHECK(!nm[0] && !len && resource_prop(p, GL_UNIFORM, GLuint(i), GL_NAME_LENGTH) == 1);
    }
    bool at3 = false, at12 = false;
    for (GLint i = 0; i < prog_int(p, GL_ACTIVE_UNIFORMS); ++i) {
        const GLint l = resource_prop(p, GL_UNIFORM, GLuint(i), GL_LOCATION);
        at3 |= l == 3 && resource_prop(p, GL_UNIFORM, GLuint(i), GL_ARRAY_SIZE) == 4 && resource_prop(p, GL_UNIFORM, GLuint(i), GL_TYPE) == GL_FLOAT_VEC4, at12 |= l == 12;
    }
    CHECK(at3 && at12);
    CHECK(resource_prop(p, GL_UNIFORM_BLOCK, 0, GL_BUFFER_BINDING) == 1 && resource_prop(p, GL_UNIFORM_BLOCK, 1, GL_BUFFER_BINDING) == 2 && resource_prop(p, GL_UNIFORM_BLOCK, 0, GL_BUFFER_DATA_SIZE) == 112);
    CHECK(resource_prop(p, GL_SHADER_STORAGE_BLOCK, 0, GL_BUFFER_BINDING) == 2 && resource_prop(p, GL_ATOMIC_COUNTER_BUFFER, 0, GL_BUFFER_BINDING) == 1 && resource_prop(p, GL_PROGRAM_OUTPUT, 0, GL_LOCATION) == 1);
    for (const char* s : {"", "[0]", "a", "main", "location 3", "binding 1", "U", "gl_Position"}) {
        CHECK(glGetUniformLocation(p, s) == -1 && glGetAttribLocation(p, s) == -1 && glGetUniformBlockIndex(p, s) == GL_INVALID_INDEX && glGetFragDataLocation(p, s) == -1);
        for (GLenum i : {GL_UNIFORM, GL_UNIFORM_BLOCK, GL_PROGRAM_INPUT, GL_PROGRAM_OUTPUT, GL_BUFFER_VARIABLE, GL_SHADER_STORAGE_BLOCK}) CHECK(glGetProgramResourceIndex(p, i, s) == GL_INVALID_INDEX);
    }
    GLint ti[2] = {};
    glGetUniformiv(p, 3, ti);
    CHECK(take_err() == GL_NO_ERROR);
    glUniformBlockBinding(p, 1, 9);
    CHECK(resource_prop(p, GL_UNIFORM_BLOCK, 1, GL_BUFFER_BINDING) == 9);
    glDeleteProgram(p);
}

void test_spirv_links() {
    const auto fs = [](const char* in) { return std::string(V460) + in + "layout(location = 0) out vec4 c; void main() { c = vec4(v); }"; };
    const auto vs = [](const char* out, const char* val) { return std::string(V460 "layout(location = 0) in vec4 pos; ") + out + "void main() { gl_Position = pos; v = " + val + "; }"; };
    struct { const char* what; std::string v, f; bool ok; } const kL[] = {
        {"narrower input", vs("layout(location = 1) out vec4 v; ", "pos"), fs("layout(location = 1) in float v; "), true},
        {"wider input", vs("layout(location = 1) out float v; ", "pos.x"), fs("layout(location = 1) in vec4 v; "), false},
        {"base type", vs("layout(location = 1) out vec4 v; ", "pos"), fs("layout(location = 1) flat in ivec4 v; "), false},
        {"interpolation may differ", vs("layout(location = 1) out vec4 v; ", "pos"), fs("layout(location = 1) noperspective in vec4 v; "), true},
        {"uniform of two types", vs("layout(location = 1) uniform vec4 u; layout(location = 1) out vec4 v; ", "u"), V460 "layout(location = 1) uniform ivec4 u; layout(location = 1) in vec4 v; layout(location = 0) out vec4 c; void main() { c = v + u; }", false},
        {"block of two layouts", vs("layout(std140, binding = 1) uniform U { vec4 a; } u; layout(location = 1) out vec4 v; ", "u.a"), V460 "layout(std140, binding = 1) uniform U { float b; vec4 a; } u; layout(location = 1) in vec4 v; layout(location = 0) out vec4 c; void main() { c = v + u.a + u.b; }", true}, // two blocks
    };
    for (const auto& k : kL) {
        std::printf("  link: %s\n", k.what);
        glDeleteProgram(linked_of({{GL_VERTEX_SHADER, k.v}, {GL_FRAGMENT_SHADER, k.f}}, kModule, {}, false, k.ok));
    }
    // Pipelines: two separable programs of modules, and one with GLSL
    const Stage1 v{GL_VERTEX_SHADER, V460 "layout(location = 0) in vec4 pos; layout(location = 3) out vec4 a; layout(location = 5, component = 1) out vec2 b; out gl_PerVertex { vec4 gl_Position; }; void main() { gl_Position = pos; a = vec4(0.25, 0.5, 0, 1); b = vec2(0, 1); }"};
    const Stage1 f{GL_FRAGMENT_SHADER, V460 "layout(location = 5, component = 1) in vec2 b; layout(location = 3) in vec4 a; layout(location = 0) out vec4 c; layout(location = 4) uniform float k; void main() { c = vec4(a.xy, b.y * k, 1); }"};
    for (int mix = 0; mix < 4; ++mix) {
        const GLuint pv = linked_of({v}, mix & 1 ? kText : kModule, {}, true), pf = linked_of({f}, mix & 2 ? kText : kModule, {}, true);
        GLuint pl;
        glGenProgramPipelines(1, &pl), glUseProgramStages(pl, GL_VERTEX_SHADER_BIT, pv), glUseProgramStages(pl, GL_FRAGMENT_SHADER_BIT, pf), glBindProgramPipeline(pl);
        glProgramUniform1f(pf, 4, 0.75f);
        constexpr float kTri[] = {-1, -1, 3, -1, -1, 3};
        clear(0, 0, 0, 0), glEnableVertexAttribArray(0), glBindBuffer(GL_ARRAY_BUFFER, 0), glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, kTri);
        glDrawArrays(GL_TRIANGLES, 0, 3), glDisableVertexAttribArray(0);
        CHECK_PX(30, 30, 0xff4080bfu);
        glBindProgramPipeline(0), glDeleteProgramPipelines(1, &pl), glDeleteProgram(pv), glDeleteProgram(pf);
        CHECK(take_err() == GL_NO_ERROR);
    }
}

// Damaged modules: a status and a log, or a program that draws something
void test_spirv_damaged() {
    const Stage1 base[] = {
        {GL_VERTEX_SHADER, V460 "layout(location = 0) in vec4 pos; layout(location = 5) uniform vec4 t[3]; layout(location = 0, xfb_buffer = 0, xfb_offset = 0) out vec4 v; layout(location = 1) out B { mat2 m; flat int i; } b; void main() { gl_Position = pos; v = t[gl_VertexID]; b.m = mat2(v); b.i = gl_InstanceID; }"},
        {GL_FRAGMENT_SHADER, V460 "struct E { vec3 a; mat2 m[2]; }; layout(location = 0) in vec4 v; layout(location = 1) in B { mat2 m; flat int i; } b; layout(std140, binding = 1) uniform U { E e[2]; } u[2]; layout(std430, binding = 2) buffer S { uint n; E e[]; } s; layout(binding = 1) uniform sampler2D t[2]; layout(binding = 1, offset = 4) uniform atomic_uint ac[2];\n"
         "layout(constant_id = 1) const int k = 2; layout(r32ui, binding = 1) uniform uimage2D im; layout(location = 9) uniform E d[2]; layout(location = 0) out vec4 c; void main() { c = v + texture(t[b.i & 1], v.xy) + u[1].e[b.i].a.xyzz + s.e[k].m[1][0].xyxy + d[1].a.xyzx; s.n = atomicCounterIncrement(ac[1]); imageAtomicAdd(im, ivec2(1), 1u); for (int i = 0; i < k; ++i) c.x += b.m[i & 1].x; }"}};
    Words m[2] = {module_of(base[0].type, base[0].src), module_of(base[1].type, base[1].src)};
    uint32_t seed = 4711, compiled = 0, links = 0, drawn = 0;
    auto rnd = [&](uint32_t n) { return seed = seed * 1664525u + 1013904223u, uint32_t(uint64_t{seed >> 1} * n >> 31); };
    DataBuffer sto(GL_SHADER_STORAGE_BUFFER, Words(256)), cnt(GL_ATOMIC_COUNTER_BUFFER, Words(64)), ubo(GL_UNIFORM_BUFFER, Words(256)), rec(GL_TRANSFORM_FEEDBACK_BUFFER, Words(1024));
    for (GLuint i = 0; i < 4; ++i) glBindBufferBase(GL_SHADER_STORAGE_BUFFER, i, sto.id), glBindBufferBase(GL_UNIFORM_BUFFER, i, ubo.id);
    glBindBufferBase(GL_ATOMIC_COUNTER_BUFFER, 1, cnt.id), glBindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER, 0, rec.id);
    const auto refused = g_pipe_errors;
    for (int i = 0; i < 12000; ++i) {
        const uint32_t which = rnd(2);
        Words bad(m[which]);
        for (uint32_t k = 1 + rnd(3); k--;) {
            const uint32_t at = 3 + rnd(uint32_t(bad.size()) - 3);
            constexpr uint32_t kVals[] = {0, 1, 2, 3, 4, 7, 15, 16, 31, 32, 33, 64, 255, 4096, 65535, 0x7fffffffu, 0x80000000u, 0xffffffffu};
            switch (rnd(4)) {
            case 0: bad[at] = kVals[rnd(18)]; break;
            case 1: bad[at] = bad[3 + rnd(uint32_t(bad.size()) - 3)]; break;
            case 2: bad[at] += rnd(5) - 2; break;
            default: bad[at] ^= 1u << rnd(32); break;
            }
        }
        if (i % 40 == 0) bad.resize(5 + rnd(uint32_t(bad.size()) - 5));
        GLuint s[2] = {glCreateShader(GL_VERTEX_SHADER), glCreateShader(GL_FRAGMENT_SHADER)};
        const GLuint p = glCreateProgram();
        GLint ok = 0;
        for (uint32_t k = 0; k < 2; ++k) {
            const Words& w = k == which ? bad : m[k];
            glShaderBinary(1, &s[k], GL_SHADER_BINARY_FORMAT_SPIR_V, w.data(), GLsizei(w.size() * 4)), glSpecializeShader(s[k], "main", 0, nullptr, nullptr);
            if (k == which) glGetShaderiv(s[k], GL_COMPILE_STATUS, &ok);
            glAttachShader(p, s[k]), glDeleteShader(s[k]);
        }
        while (glGetError() != GL_NO_ERROR) {}
        compiled += uint32_t(ok);
        glLinkProgram(p);
        if (prog_int(p, GL_LINK_STATUS)) {
            ++links;
            if (links % 4 == 0) ++drawn, exercise(p);
        }
        while (glGetError() != GL_NO_ERROR) {}
        glDeleteProgram(p);
    }
    glFinish(), g_pipe_errors = refused;
    for (GLuint i = 0; i < 4; ++i) glBindBufferBase(GL_SHADER_STORAGE_BUFFER, i, 0), glBindBufferBase(GL_UNIFORM_BUFFER, i, 0);
    glBindBufferBase(GL_ATOMIC_COUNTER_BUFFER, 1, 0), glBindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER, 0, 0);
    std::printf("  damaged modules: %u of 12000 compile, %u link, %u drawn\n", compiled, links, drawn);
    CHECK(compiled > 500 && compiled < 11000 && links > 200);
    clear(0, 0, 0, 0), glFinish();
}

int spirv_main() {
    g_hw = true, setup();
    {
        HwScope hw;
        glViewport(0, 0, kW, kH);
        test_spirv_api();
        test_spirv_queries();
        test_spirv_links();
        test_spirv_scenes();
        test_spirv_damaged();
    }
    glsl_shutdown();
    CHECK(g_pipe_errors == 0);
    std::printf("GL SPIR-V TEST %s (%d checks, %d failed)\n", g_fail ? "FAIL" : "PASS", g_checks, g_fail);
    return g_fail != 0;
}
