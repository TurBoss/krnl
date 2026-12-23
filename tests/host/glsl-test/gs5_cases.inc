// GL_ARB_gpu_shader5: what compiles and links, results of the built-ins
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

static const std::string kG5 = "#version 150\n#extension GL_ARB_gpu_shader5 : require\n";
static const std::string kG5v = "#version 150\nin vec4 p; void main() { gl_Position = p; }";
static const std::string kG5f = "#version 150\nout vec4 c; void main() { c = vec4(1.0); }";
static std::string gs5_log;

static bool gs5_compile(Stage st, const std::string& src, Shader& sh, bool on = true) {
    Options op;
    op.max_version = 440, op.gpu_shader5 = on, op.separate = op.texture_gather = op.cube_array = true, op.max_varying_vec4s = 32;
    const bool ok = compile(st, src.data(), src.size(), op, sh);
    return gs5_log += L(sh.log), ok;
}
// 0: does not compile, 1: does not link, 2: links
static int gs5_link(const std::string& vs, const std::string& gs, const std::string& fs, Program& p, bool on = true) {
    Shader v, g, f;
    gs5_log.clear();
    bool ok = gs5_compile(Stage::kVertex, vs.empty() ? kG5v : vs, v, on) & gs5_compile(Stage::kFragment, fs.empty() ? kG5f : fs, f, on);
    if (!gs.empty()) ok &= gs5_compile(Stage::kGeometry, gs, g, on);
    if (!ok) return 0;
    ok = link(v, f, nullptr, 0, p, nullptr, 0, {}, gs.empty() ? nullptr : &g);
    gs5_log += L(p.log);
    if (!ok) return 1;
    for (uint32_t s = 0; s < kLinkStages; ++s) {
        const char* err = nullptr;
        if (!p.has(s)) continue;
        CHECK(validate(p.stage(s), &err), "stage %u: %s", s, err ? err : "");
        if (verbose) dump_module("stage", p.stage(s));
    }
    return 2;
}
#define GS5(want, v, g, f)                                                                                             \
    do {                                                                                                               \
        Program p_;                                                                                                    \
        const int got_ = gs5_link(v, g, f, p_);                                                                        \
        CHECK(got_ == (want) && gs5_log.find("internal") == std::string::npos, "got %d: %s", got_, gs5_log.c_str());   \
        if (verbose && got_ < 2) printf("  %s", gs5_log.c_str());                                                      \
    } while (0)
#define GS5_F(want, decl, body) GS5(want, kG5 + "in vec4 p; out vec4 v; void main() { gl_Position = v = p; }", "", kG5 + decl + "\nout vec4 c;\nvoid main() {\n c = vec4(0.0);\n" + body + "\n}\n")
#define GS5_V(want, decl, body) GS5(want, kG5 + decl + "\nin vec4 p;\nvoid main() {\n gl_Position = p;\n" + body + "\n}\n", "", "")
#define GS5_G(want, decl, body) GS5(want, "", kG5 + decl + "\nvoid main() {\n" + body + "\n}\n", "")

// The fragment shader computes ok from uniforms, which keeps the compiler from folding
static void gs5_run(const std::string& decl, const std::string& expr, int line) {
    Options o;
    o.max_version = 400, o.gpu_shader5 = true;
    Run r;
    const bool built = r.build("#version 150\nin vec4 pos; void main() { gl_Position = pos; }",
                               kG5 + "uniform int z; uniform float fz;\nout vec4 c;\n" + decl + "\nvoid main() { bool ok = true; " + expr + " c = vec4(ok ? 1.0 : 0.0); }", o);
    CHECK(built, "line %d", line);
    if (!built) return;
    CHECK(r.exec() && r.color[0] == 1.0f, "line %d: %s", line, expr.c_str());
}
#define GS5_X(expr) gs5_run("", expr, __LINE__)

static void run_gs5() {
    const std::string gl = "layout(points) in; layout(points, max_vertices = 3) out;\n";
    {
        Program p;
        CHECK(gs5_link("", "", kG5f, p, false) == 2, "%s", gs5_log.c_str());
        CHECK(gs5_link("", "", kG5 + "out vec4 c; void main() { c = vec4(1.0); }", p, false) == 0, "extension offered");
    }
    // Integer functions
    GS5_X("ok = bitfieldExtract(z + 0xf0, 4, 4) == -1 && bitfieldExtract(uint(z) + 0xf0u, 4, 4) == 15u && bitfieldExtract(z + 5, 3, z) == 0;");
    GS5_X("ok = bitfieldExtract(~z, z, 32) == -1 && bitfieldExtract(uint(~z), z, 32) == 0xffffffffu && bitfieldExtract(z + 0x50, 4, 4) == 5;");
    GS5_X("ok = bitfieldInsert(z, ~z, 4, 8) == 0xff0 && bitfieldInsert(~z, z, 0, 32) == 0 && bitfieldInsert(z + 7, ~z, 5, z) == 7;");
    GS5_X("ok = bitfieldReverse(z + 1) == int(0x80000000u) && bitfieldReverse(uint(z) + 0x12345678u) == 0x1e6a2c48u;");
    GS5_X("ok = bitCount(~z) == 32 && bitCount(z) == 0 && bitCount(uvec2(uint(z) + 0x12345678u, 1u)) == ivec2(13, 1);");
    GS5_X("ok = findLSB(z) == -1 && findLSB(z + 1) == 0 && findLSB(z + 0xc0) == 6 && findLSB(uint(z) + 0x80000000u) == 31;");
    GS5_X("ok = findMSB(z) == -1 && findMSB(~z) == -1 && findMSB(z - 2) == 0 && findMSB(z + 0x7fffffff) == 30 && findMSB(uint(~z)) == 31 && findMSB(z - 129) == 7;");
    GS5_X("ok = findMSB(uint(z) + 0xffffff80u) == 31 && findMSB(uint(z) + 0x01ffffffu) == 24;");
    GS5_X("uint k; uint s = uaddCarry(uint(~z), uint(z) + 1u, k); ok = s == 0u && k == 1u; s = uaddCarry(uint(z) + 2u, 3u, k); ok = ok && s == 5u && k == 0u;");
    GS5_X("uvec2 b; uvec2 d = usubBorrow(uvec2(z + 1, z + 3), uvec2(2u), b); ok = d == uvec2(0xffffffffu, 1u) && b == uvec2(1u, 0u);");
    GS5_X("uint h, l; umulExtended(uint(~z), uint(~z), h, l); ok = h == 0xfffffffeu && l == 1u; umulExtended(uint(z) + 0x12345678u, 0x9abcdef0u, h, l); ok = ok && h == 0x0b00ea4eu && l == 0x242d2080u;");
    GS5_X("int h, l; imulExtended(~z, z + 5, h, l); ok = h == -1 && l == -5; imulExtended(z - 70000, z - 80000, h, l); ok = ok && h == 1 && l == 1305032704;");
    GS5_X("int h, l; imulExtended(z + int(0x80000000u), z + int(0x80000000u), h, l); ok = h == 0x40000000 && l == 0;");
    // Parts of floats
    GS5_X("int e; float m = frexp(fz + 6.0, e); ok = m == 0.75 && e == 3; m = frexp(fz - 0.25, e); ok = ok && m == -0.5 && e == -1; m = frexp(fz, e); ok = ok && m == 0.0 && e == 0;");
    GS5_X("ivec2 e; vec2 m = frexp(vec2(fz + 1.0, 1000.0 + fz), e); ok = m == vec2(0.5, 1000.0 / 1024.0) && e == ivec2(1, 10);");
    GS5_X("ok = ldexp(fz + 0.75, z + 3) == 6.0 && ldexp(vec2(fz - 1.0), ivec2(z - 2, z)) == vec2(-0.25, -1.0) && ldexp(fz + 1.0, z - 126) > 0.0 && ldexp(fz + 1.0, z + 127) > 1e38;");
    GS5_X("ok = fma(fz + 2.0, 3.0, 4.0) == 10.0 && fma(vec3(fz + 1.0), vec3(2.0), vec3(1.0)) == vec3(3.0);");
    GS5_X("precise float a = fz + 1.0; precise vec2 b; b = vec2(a); ok = b.x + a == 2.0;");
    // Conversions and overloads
    GS5_X("uint u = z + 3; uvec2 v = ivec2(z); ok = u == 3u && v == uvec2(0u) && (u + (z + 1)) == 4u && (z | 5u) == 5u && u > z;");
    GS5_F(0, "int f(uint a) { return 1; } int f(float a) { return 2; } uniform int i;", "c.x = float(f(i));");
    gs5_run("int f(uint a, int b) { return 1; } int f(int a, uint b) { return 2; } int f(int a, float b) { return 3; }", "ok = f(z, 1u) == 2 && f(1u, z) == 1;", __LINE__);
    GS5_F(0, "int f(uint a, int b) { return 1; } int f(int a, uint b) { return 2; } uniform int i;", "c.x = float(f(i, i));");
    GS5_F(0, "uniform int i;", "int k = 1u;");
    GS5_F(0, "uniform int i;", "int k = i; k += 1u;");
    GS5_F(2, "uniform uint u; uniform int i;", "switch (u) { case 1: c.x = 1.0; break; } switch (i) { case 1u: c.y = 1.0; }");
    GS5(0, "", "", "#version 150\nuniform int i; out vec4 c; void main() { uint u = i; c = vec4(u); }");
    // gl_SampleMaskIn, fma in vertex shaders
    GS5_F(2, "", "c.x = float(gl_SampleMaskIn[0] & 1);");
    GS5_V(0, "", "gl_Position.x = float(gl_SampleMaskIn[0]);");
    // Gathers
    GS5_F(2, "uniform sampler2D s; uniform ivec2 o; in vec4 v;", "c = textureGatherOffset(s, v.xy, o) + textureGatherOffset(s, v.xy, ivec2(1, -2), 2) + textureGather(s, v.xy, 3);");
    GS5_F(2, "uniform sampler2DRect s; uniform ivec2 o; in vec4 v;", "c = textureGatherOffset(s, v.xy, o, 1) + textureGather(s, v.xy);");
    GS5_F(2, "#extension GL_ARB_texture_cube_map_array : require\nuniform sampler2DShadow s; uniform samplerCubeArrayShadow a; uniform ivec2 o; in vec4 v;", "c = textureGather(s, v.xy, 0.5) + textureGatherOffset(s, v.xy, 0.5, o) + textureGather(a, v, 0.5);");
    GS5_F(2, "uniform isampler2DArray s; in vec4 v;", "const ivec2 o[4] = ivec2[4](ivec2(0), ivec2(1, 0), ivec2(0, 1), ivec2(-1)); c = vec4(textureGatherOffsets(s, v.xyz, o, 1));");
    GS5_F(0, "uniform sampler2D s; uniform ivec2 o[4]; in vec4 v;", "c = textureGatherOffsets(s, v.xy, o);");
    GS5_F(0, "uniform sampler2D s; uniform int k; in vec4 v;", "c = textureGather(s, v.xy, k);");
    GS5_F(0, "uniform sampler2D s; in vec4 v;", "c = textureGather(s, v.xy, 4);");
    GS5_F(0, "uniform sampler2DShadow s; in vec4 v;", "c = textureGather(s, v.xy, 0.5, 1);");
    // Dynamically uniform indices
    GS5_F(2, "uniform sampler2D s[4]; uniform int k; in vec4 v;", "c = texture(s[k], v.xy) + texture(s[k + 1], v.xy);");
    GS5(0, "", "", "#version 150\nuniform sampler2D s[4]; uniform int k; out vec4 c; void main() { c = texture(s[k], vec2(0.0)); }");
    GS5_F(2, "uniform B { vec4 a; mat3 m; float f[3]; } b[3]; uniform int k;", "c = b[k].a + b[k].f[k] + vec4(b[2 - k].m[k], b[k].m[1][k]);");
    GS5(0, "", "", "#version 150\nuniform B { vec4 a; } b[3]; uniform int k; out vec4 c; void main() { c = b[k].a; }");
    GS5_F(2, "struct I { sampler2D t, u; }; struct S { sampler2D t; float f; I i; }; uniform S s[2]; uniform int k; in vec4 v;", "c = texture(s[k].t, v.xy) * s[k].f + texture(s[k].i.u, v.xy);");
    GS5_X("ok = floatBitsToUint(ldexp(fz - 1.0, z - 127)) == 0x80000000u && ldexp(fz + 7.888609052210118e-31, z - 27) == 0.0;");
    GS5_X("const vec2 d = ldexp(vec2(0.5, 1.0), ivec2(-127, 127)); ok = d.x == 0.0 && d.y > 1.7e38;");
    // Interpolation
    GS5_F(2, "in vec4 v;", "c = interpolateAtCentroid(v) + interpolateAtSample(v, 1) + interpolateAtOffset(v, vec2(0.25));");
    GS5(2, kG5 + "in vec4 p; out vec2 a[3]; flat out float b; void main() { gl_Position = p; a[0] = a[1] = a[2] = p.xy; b = p.x; }", "",
        kG5 + "in vec2 a[3]; flat in float b; uniform int k; out vec4 c; void main() { c = vec4(interpolateAtCentroid(a[k]), interpolateAtSample(a[1], k).y, interpolateAtOffset(b, vec2(0.0))); }");
    GS5_F(0, "in vec4 v;", "c.xy = interpolateAtCentroid(v.xy);");
    {
        const std::string v = "#version 440\nin vec4 p; out vec4 v; out S { vec3 m[2]; } s; void main() { gl_Position = v = p; s.m[0] = s.m[1] = p.xyz; }";
        const std::string h = "#version 440\nin vec4 v; in S { vec3 m[2]; } s; uniform int k; out vec4 c; void main() { ", e = " }";
        GS5(2, v, "", h + "c = interpolateAtCentroid(v.wzyx) + interpolateAtSample(v.xxz.zyx, 1).xyzz + interpolateAtOffset(v[k], vec2(0.1));" + e);
        GS5(2, v, "", h + "c.xy = interpolateAtOffset(s.m[k].zx, vec2(0.1)); c.z = interpolateAtCentroid(s.m[1].y);" + e);
        GS5(0, v, "", h + "vec4 l = v; c.xy = interpolateAtCentroid(l.xy);" + e);
        GS5(0, v, "", h + "c.xy = interpolateAtCentroid((v + 1.0).xy);" + e);
        // Arrays of uniform blocks are sized by their highest index (GLSL 4.50 section 4.1.9)
        const std::string u = "#version 150\nuniform U { vec4 a[]; vec2 z[]; vec4 b[]; } ", m = " uniform int k; out vec4 c; void main() { ";
        {
            Program q;
            const int got = gs5_link("", "", u + "; layout(std140) uniform W { vec4 a2[]; vec2 z2[]; vec4 b2[]; } w;" + m + "c = a[2] + b[1] + w.a2[2] + w.b2[1]; }", q);
            CHECK(got == 2 && q.blocks.size() == 2, "got %d: %s", got, gs5_log.c_str());
            for (size_t i = 0; i < q.blocks.size(); ++i) CHECK(q.blocks[i].size == 96, "block of %u bytes", q.blocks[i].size);
        }
        GS5(2, "", "", u + "i;" + m + "c = i.a[2] + i.b[1]; }");
        GS5(0, "", "", u + "i;" + m + "c = i.a[k]; }");
        GS5(0, "", "", u + "; " + m + "c = b[k]; }");
        GS5(0, "", "", u + "; " + m + "c = vec4(b.length()); }");
        const std::string iv = "in vec4 p; invariant out float d; void main() { gl_Position = p; d = p.z; }", fr = "in float d; out vec4 c; void main() { c = vec4(1.0); }";
        for (const char* n : {"#version 330\n", "#version 410\n"}) GS5(1, n + iv, "", n + fr);
        GS5(2, "#version 420\n" + iv, "", "#version 420\n" + fr);
    }
    GS5_F(0, "in vec4 v;", "c.x = interpolateAtOffset(v[1], vec2(0.0));");
    GS5_F(0, "in vec4 v;", "vec4 l = v; c = interpolateAtCentroid(l);");
    GS5_F(0, "in vec4 v;", "c = interpolateAtCentroid(v + 1.0);");
    GS5_F(0, "uniform vec4 u;", "c = interpolateAtSample(u, 0);");
    GS5_V(0, "", "gl_Position = interpolateAtCentroid(p);");
    // sample and precise
    const std::string sv = kG5 + "in vec4 p; sample out vec4 v; void main() { gl_Position = v = p; }";
    {
        Program p;
        CHECK(gs5_link(sv, "", kG5 + "sample in vec4 v; out vec4 c; void main() { c = v; }", p) == 2, "%s", gs5_log.c_str());
        bool found = false;
        for (const Io& i : p.fs.inputs) found |= i.sem == Sem::kGeneric && i.sample;
        CHECK(found, "no input per sample");
    }
    GS5(1, sv, "", kG5 + "in vec4 v; out vec4 c; void main() { c = v; }");
    GS5_F(1, "sample in vec4 v;", "c = v;");
    GS5_F(0, "centroid sample in vec4 v;", "c = v;");
    GS5_F(0, "sample out vec4 d;", "");
    GS5_F(0, "sample uniform vec4 d;", "");
    GS5_V(0, "sample in vec4 d;", "");
    GS5_V(2, "out vec4 d; precise d; precise gl_Position; precise out vec4 e; vec4 f(precise vec4 x) { precise vec4 y = x; return y; }", "d = e = f(p); float q; precise q; q = 1.0;");
    GS5_V(0, "out vec4 d;", "d = p; precise d;");
    GS5_V(0, "", "float d = 1.0; { precise d; }");
    GS5_V(0, "", "precise nothing;");
    // Invocations
    {
        Program p;
        CHECK(gs5_link("", kG5 + "layout(points, invocations = 4) in; layout(points, max_vertices = 3) out; void main() { gl_Position = vec4(gl_InvocationID); EmitVertex(); }", "", p) == 2 &&
              p.gs.gs_invocations == 4, "%s", gs5_log.c_str());
    }
    GS5_G(2, gl + "layout(invocations = 32) in; layout(invocations = 32) in;", "EmitVertex();");
    GS5_G(0, gl + "layout(invocations = 33) in;", "");
    GS5_G(0, gl + "layout(invocations = 0) in;", "");
    GS5_G(0, gl + "layout(invocations = 2) in; layout(invocations = 3) in;", "");
    GS5_G(0, gl + "layout(invocations = 2) out;", "");
    GS5_G(0, gl, "gl_InvocationID = 1;");
    // Streams
    const std::string two = gl + "layout(stream = 1) out vec4 a; layout(stream = 0) out vec4 b;\n";
    {
        Program p;
        CHECK(gs5_link("", kG5 + two + "void main() { a = b = vec4(1.0); gl_Position = b; EmitStreamVertex(0); EndStreamPrimitive(0); EmitStreamVertex(1); EndStreamPrimitive(1); }",
                       kG5 + "in vec4 b; out vec4 c; void main() { c = b; }", p) == 2, "%s", gs5_log.c_str());
        uint32_t seen = 0;
        for (const Inst& i : p.gs.code) if (i.op == Op::kEmit) seen |= 1u << i.unit;
        CHECK(seen == 3, "streams 0x%x", seen);
    }
    GS5(1, "", kG5 + two + "void main() { a = b = vec4(1.0); EmitStreamVertex(1); }", kG5 + "in vec4 a; out vec4 c; void main() { c = a; }");
    GS5_G(2, gl + "layout(stream = 2) out; out vec4 a; out B { layout(stream = 2) vec4 d; } ; layout(stream = 0) out;", "a = d = vec4(1.0); EmitStreamVertex(2);");
    GS5_G(0, gl + "layout(stream = 2) out B { layout(stream = 1) vec4 d; } ;", "");
    GS5_G(0, gl + "layout(stream = 4) out vec4 a;", "");
    GS5_G(0, gl + "layout(stream = 2, stream = 1) out vec4 a;", "");
    GS5_G(0, gl + "layout(stream = -2) out vec4 a;", "");
    GS5_G(0, gl + "layout(stream = 1) in vec4 a[];", "");
    GS5_V(0, "layout(stream = 1) out vec4 a;", "");
    GS5_G(1, gl, "EmitStreamVertex(4);");
    GS5_G(1, gl, "EmitStreamVertex(-1);");
    GS5_G(0, gl + "uniform int k;", "EmitStreamVertex(k);");
    GS5_G(1, "layout(points) in; layout(line_strip, max_vertices = 3) out;", "EmitStreamVertex(1);");
    GS5_G(2, "layout(points) in; layout(line_strip, max_vertices = 3) out;", "EmitStreamVertex(0);");
    GS5_V(0, "", "EmitStreamVertex(0);");
}
