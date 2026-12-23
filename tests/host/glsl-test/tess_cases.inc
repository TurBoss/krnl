// GL_ARB_tessellation_shader: what compiles and links, and the modules of it
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

struct TessSrc {
    std::string v = "", c = "", e = "", g = "", f = "";
    bool separable = false;
    bool on = true;
    uint32_t max_version = 430;
};
static const std::string kT4 = "#version 400\n";
static const std::string kTv = kT4 + "in vec4 p; void main() { gl_Position = p; }";
static const std::string kTc = kT4 + "layout(vertices = 3) out; void main() { gl_out[gl_InvocationID].gl_Position = gl_in[gl_InvocationID].gl_Position; gl_TessLevelOuter[0] = 2.0; gl_TessLevelInner[0] = 3.0; }";
static const std::string kTe = kT4 + "layout(triangles) in; void main() { gl_Position = gl_TessCoord.x * gl_in[0].gl_Position + gl_TessCoord.y * gl_in[1].gl_Position; }";
static const std::string kTf = kT4 + "out vec4 c; void main() { c = vec4(1.0); }";

static bool tess_compile(Stage st, const std::string& src, const TessSrc& o, Shader& sh) {
    Options op;
    op.max_version = o.max_version, op.tessellation = o.on, op.separate = true, op.max_cull_distances = 8, op.max_varying_vec4s = 32;
    return compile(st, src.data(), src.size(), op, sh);
}
static std::string tess_log;
// 0: does not compile, 1: does not link, 2: links
static int tess_link(const TessSrc& o, Program& p) {
    Shader v, c, e, g, f;
    tess_log.clear();
    bool ok = tess_compile(Stage::kVertex, o.v.empty() ? kTv : o.v, o, v) && tess_compile(Stage::kFragment, o.f.empty() ? kTf : o.f, o, f);
    if (!o.c.empty()) ok &= tess_compile(Stage::kTessCtrl, o.c, o, c);
    if (!o.e.empty()) ok &= tess_compile(Stage::kTessEval, o.e, o, e);
    if (!o.g.empty()) ok &= tess_compile(Stage::kGeometry, o.g, o, g);
    for (Shader* s : {&v, &c, &e, &g, &f}) tess_log += L(s->log);
    if (!ok) return 0;
    ok = link(v, f, nullptr, 0, p, nullptr, 0, {}, o.g.empty() ? nullptr : &g, o.separable, o.c.empty() ? nullptr : &c, o.e.empty() ? nullptr : &e);
    tess_log += L(p.log);
    if (!ok) return 1;
    for (uint32_t s = 0; s < kLinkStages; ++s) {
        const char* err = nullptr;
        if (!p.has(s)) continue;
        CHECK(validate(p.stage(s), &err), "stage %u: %s", s, err ? err : "");
        if (verbose) dump_module("stage", p.stage(s));
    }
    return 2;
}
#define TESS(want, ...)                                                                                                \
    do {                                                                                                               \
        Program p_;                                                                                                    \
        const int got_ = tess_link(TessSrc{__VA_ARGS__}, p_);                                                          \
        CHECK(got_ == (want) && tess_log.find("internal") == std::string::npos, "got %d: %s", got_, tess_log.c_str());                                                   \
        if (verbose && got_ < 2) printf("  %s", tess_log.c_str());                                                     \
    } while (0)

static std::string tc(const std::string& decl, const std::string& body) {
    return kT4 + "layout(vertices = 3) out;\n" + decl + "\nvoid main() {\n" + body + "\n}\n";
}
static std::string te(const std::string& decl, const std::string& body) {
    return kT4 + "layout(triangles, equal_spacing, cw) in;\n" + decl + "\nvoid main() {\n gl_Position = gl_in[0].gl_Position;\n" + body + "\n}\n";
}

static void run_tess() {
    const std::string x = "#version 150\n#extension GL_ARB_tessellation_shader : require\n";
    TESS(2, .c = kTc, .e = kTe);
    TESS(2, .e = kTe);
    TESS(2, .c = x + kTc.substr(13), .e = x + kTe.substr(13));
    TESS(0, .c = "#version 150\n" + kTc.substr(13), .e = kTe);
    const std::string x14 = "#version 140\n#extension GL_ARB_tessellation_shader : require\n";
    TESS(2, .c = x14 + kTc.substr(13), .e = x14 + kTe.substr(13));
    TESS(0, .c = x14 + "layout(vertices = 3) out; out B { vec4 a; } b[]; void main() { }", .e = kTe);
    TESS(0, .v = x.substr(0, 13) + kTv.substr(13), .c = x + kTc.substr(13), .f = x.substr(0, 13) + kTf.substr(13), .on = false, .max_version = 330);
    const std::string in = "in gl_PerVertex { vec4 gl_Position; } gl_in[];\n", out = "out gl_PerVertex { vec4 gl_Position; }";
    TESS(1, .c = kTc);
    const std::string sv = kT4 + "in vec4 p; " + out + "; void main() { gl_Position = p; }";
    TESS(2, .v = sv, .c = tc(in + out + "gl_out[];", "gl_out[gl_InvocationID].gl_Position = gl_in[0].gl_Position;"), .separable = true);
    TESS(2, .v = sv, .e = te(in + out + ";", ""), .separable = true);
    TESS(1, .e = kTe, .separable = true);
    {
        for (const char* v : {"110", "120"}) { // the extension enables the stages and their qualifiers in any version
            const std::string head = std::string("#version ") + v + "\n#extension GL_ARB_tessellation_shader : enable\nuniform float f[gl_MaxDrawBuffers >= 1 ? 1 : -1];\n";
            Shader sh;
            CHECK(tess_compile(Stage::kTessCtrl, head + "layout(vertices = 1) out; void main() { gl_TessLevelInner[0] = f[0]; }", {}, sh), "control shader of version %s", v);
            CHECK(tess_compile(Stage::kTessEval, head + "void main() { gl_Position = vec4(f[0]); }", {}, sh), "evaluation shader of version %s", v);
        }
        Program p;
        CHECK(tess_link({.c = tc("patch out vec3 a; out vec2 b[];", "a = vec3(1.0); b[gl_InvocationID] = vec2(0.5); gl_out[gl_InvocationID].gl_Position = vec4(gl_PatchVerticesIn, gl_PrimitiveID, 0, 1);"),
                         .e = kT4 + "layout(quads, fractional_odd_spacing, cw, point_mode) in; patch in vec3 a; in vec2 b[]; void main() { gl_Position = vec4(a.x + b[2].y + gl_TessLevelOuter[3] + gl_TessLevelInner[1]); }"}, p) == 2, "%s", tess_log.c_str());
        CHECK(p.tc.patch_vertices == 3 && p.te.domain == Domain::kQuads && p.te.spacing == Spacing::kFractionalOdd && !p.te.ccw && p.te.point_mode, "modes");
    }
    // Layouts
    TESS(1, .c = kT4 + "void main() {}", .e = kTe);
    TESS(1, .c = kTc, .e = kT4 + "layout(equal_spacing) in; void main() { gl_Position = vec4(0); }");
    TESS(0, .c = kT4 + "layout(vertices = 0) out; void main() {}", .e = kTe);
    TESS(0, .c = kT4 + "layout(vertices = 33) out; void main() {}", .e = kTe);
    TESS(0, .c = kT4 + "layout(vertices = 3) out; layout(vertices = 4) out; void main() {}", .e = kTe);
    TESS(2, .c = kT4 + "layout(vertices = 3) out; layout(vertices = 3) out; void main() {}", .e = kTe);
    TESS(0, .c = kT4 + "layout(vertices = 3) in; void main() {}", .e = kTe);
    TESS(0, .c = kT4 + "layout(vertices = 3) out vec4 a[]; void main() {}", .e = kTe);
    TESS(0, .c = kTc, .e = kT4 + "layout(triangles, quads) in; void main() { gl_Position = vec4(0); }");
    TESS(0, .c = kTc, .e = kT4 + "layout(triangles) in; layout(isolines) in; void main() { gl_Position = vec4(0); }");
    TESS(0, .c = kTc, .e = kT4 + "layout(triangles, cw) in; layout(ccw) in; void main() { gl_Position = vec4(0); }");
    TESS(0, .c = kTc, .e = kT4 + "layout(triangles) out; void main() { gl_Position = vec4(0); }");
    TESS(0, .v = kT4 + "layout(triangles) in; void main() { gl_Position = vec4(0); }", .c = kTc, .e = kTe);
    // Arrays of the vertices
    TESS(2, .v = kT4 + "in vec4 p; out vec4 a; void main() { gl_Position = a = p; }", .c = tc("in vec4 a[]; out vec4 b[];", "b[gl_InvocationID] = a[gl_InvocationID] + vec4(a.length(), b.length(), gl_in.length(), gl_out.length());"), .e = te("in vec4 b[];", "gl_Position += b[1];"));
    TESS(1, .c = tc("in vec4 a[];", "gl_out[gl_InvocationID].gl_Position = a[0];"), .e = kTe);
    TESS(0, .c = tc("in vec4 a[3];", ""), .e = kTe);
    TESS(2, .c = tc("in vec4 a[gl_MaxPatchVertices]; out vec4 b[3];", ""), .e = kTe);
    TESS(0, .c = tc("out vec4 b[4];", ""), .e = kTe);
    TESS(0, .c = kT4 + "out vec4 b[4]; layout(vertices = 3) out; void main() {}", .e = kTe);
    TESS(0, .c = tc("in vec4 a;", ""), .e = kTe);
    TESS(0, .c = tc("out vec4 a;", ""), .e = kTe);
    TESS(0, .e = te("in vec4 a;", ""));
    TESS(0, .c = tc("out vec4 b[];", "b[0] = vec4(1.0);"), .e = kTe);
    TESS(0, .c = tc("out vec4 b[];", "int i = gl_InvocationID; b[i] = vec4(1.0);"), .e = kTe);
    TESS(0, .c = tc("out vec4 b[];", "b[gl_InvocationID + 0] = vec4(1.0);"), .e = kTe);
    TESS(0, .c = tc("out vec4 b[];", "gl_InvocationID = 1;"), .e = kTe);
    TESS(0, .c = tc("out vec4 b[];", "vec4 x = b[3];"), .e = kTe);
    TESS(0, .c = tc("in vec4 a[];", "a[0] = vec4(1.0);"), .e = kTe);
    TESS(0, .c = tc("", "vec4 x = gl_in[32].gl_Position;"), .e = kTe);
    TESS(0, .c = kTc, .e = te("in vec4 a[];", "a[0] = vec4(1.0);"));
    TESS(0, .c = kTc, .e = te("patch in vec4 a;", "a = vec4(1.0);"));
    TESS(0, .c = kTc, .e = te("", "gl_TessLevelOuter[0] = 1.0;"));
    TESS(0, .c = kTc, .e = te("", "gl_TessCoord.x = 1.0;"));
    // patch
    TESS(0, .c = tc("patch in vec4 a;", ""), .e = kTe);
    TESS(0, .c = kTc, .e = te("patch out vec4 a;", ""));
    TESS(0, .v = kT4 + "patch out vec4 a; void main() { gl_Position = a = vec4(0); }", .c = kTc, .e = kTe);
    TESS(0, .c = tc("patch flat out vec4 a;", ""), .e = kTe);
    TESS(0, .c = tc("patch patch out vec4 a;", ""), .e = kTe);
    TESS(0, .c = tc("patch out bool a;", ""), .e = kTe);
    TESS(1, .c = tc("out vec4 a[];", "a[gl_InvocationID] = vec4(1.0);"), .e = te("patch in vec4 a;", "gl_Position += a;"));
    TESS(1, .c = tc("patch out vec4 a;", "a = vec4(1.0);"), .e = te("in vec4 a[];", "gl_Position += a[0];"));
    TESS(1, .c = tc("patch out vec4 a;", "a = vec4(1.0);"), .e = te("patch in vec3 a;", "gl_Position.xyz += a;"));
    TESS(2, .c = tc("patch out vec4 a[3]; patch out mat3 m;", "a[gl_InvocationID] = vec4(1.0); m[gl_PrimitiveID % 3][gl_InvocationID] = 2.0; m[1] += a[0].xyz;"), .e = te("patch in vec4 a[3]; patch in mat3 m;", "gl_Position += a[int(gl_TessCoord.x)]; gl_Position.xyz += m[gl_PrimitiveID][1] * m[2];"));
    // Blocks
    TESS(2, .v = kT4 + "in vec4 p; out B { vec4 a; flat int i[2]; } o; void main() { gl_Position = p; o.a = p; o.i[0] = o.i[1] = 1; }",
         .c = tc("in B { vec4 a; flat int i[2]; } v[]; out C { vec4 a; int i[2]; } o[]; patch out D { vec2 a, b; } d;",
                 "o[gl_InvocationID].a = v[gl_InvocationID].a; o[gl_InvocationID].i[gl_PrimitiveID] = v[1].i[gl_InvocationID]; barrier(); d.a = o[2].a.xy; d.b = o[gl_InvocationID ^ 1].a.zw;"),
         .e = te("in C { vec4 a; int i[2]; } o[]; patch in D { vec2 a, b; } d;", "gl_Position += o[gl_PrimitiveID].a * o[2].i[1] + d.a.xyxy + d.b.xyxy;"));
    TESS(0, .c = tc("out C { vec4 a; } o;", ""), .e = kTe);
    TESS(1, .c = tc("out C { vec4 a; } o[];", "o[gl_InvocationID].a = vec4(1.0);"), .e = te("in C { vec3 a; } o[];", "gl_Position.xyz += o[0].a;"));
    TESS(2, .c = tc("in gl_PerVertex { vec4 gl_Position; float gl_ClipDistance[2]; } gl_in[]; out gl_PerVertex { vec4 gl_Position; float gl_ClipDistance[2]; } gl_out[];", "gl_out[gl_InvocationID].gl_Position = vec4(1.0); gl_out[gl_InvocationID].gl_ClipDistance[1] = gl_in[gl_InvocationID].gl_ClipDistance[1];"),
         .e = te("in gl_PerVertex { vec4 gl_Position; float gl_ClipDistance[2]; } gl_in[]; out gl_PerVertex { vec4 gl_Position; float gl_ClipDistance[2]; };", "gl_ClipDistance[0] = gl_in[2].gl_ClipDistance[1]; gl_ClipDistance[1] = 1.0;"),
         .v = kT4 + "in vec4 p; out gl_PerVertex { vec4 gl_Position; float gl_ClipDistance[2]; }; void main() { gl_Position = p; gl_ClipDistance[0] = gl_ClipDistance[1] = p.x; }");
    TESS(0, .c = tc("out gl_PerVertex { vec4 gl_Position; } o[];", ""), .e = kTe);
    // barrier()
    TESS(2, .c = tc("", "gl_TessLevelOuter[0] = 1.0; barrier(); gl_TessLevelOuter[1] = gl_TessLevelOuter[0];"), .e = kTe);
    TESS(0, .c = tc("", "if (gl_InvocationID == 0) barrier();"), .e = kTe);
    TESS(0, .c = tc("", "for (int i = 0; i < 2; ++i) barrier();"), .e = kTe);
    TESS(0, .c = tc("void f() { barrier(); }", "f();"), .e = kTe);
    TESS(0, .c = tc("", "if (gl_InvocationID == 0) return; barrier();"), .e = kTe);
    TESS(0, .c = kTc, .e = te("", "barrier();"));
    // Limits
    TESS(2, .c = tc("uniform int k[gl_MaxPatchVertices + gl_MaxTessGenLevel + gl_MaxTessPatchComponents + gl_MaxTessControlInputComponents + gl_MaxTessControlOutputComponents + gl_MaxTessControlTextureImageUnits"
                    " + gl_MaxTessControlTotalOutputComponents + gl_MaxTessEvaluationInputComponents + gl_MaxTessEvaluationOutputComponents + gl_MaxTessEvaluationTextureImageUnits];",
                    "gl_TessLevelOuter[0] = gl_MaxTessControlUniformComponents + gl_MaxTessEvaluationUniformComponents;"), .e = kTe);
    TESS(2, .c = tc("patch out vec4 a[30];", "a[gl_InvocationID] = vec4(1.0);"), .e = te("patch in vec4 a[30];", "gl_Position += a[gl_PrimitiveID];"));
    TESS(1, .c = tc("patch out vec4 a[31];", "a[gl_InvocationID] = vec4(1.0);"), .e = te("patch in vec4 a[31];", "gl_Position += a[gl_PrimitiveID];"));
    auto v430 = [](std::string t) { return t.replace(9, 3, "430"); };
    TESS(2, .c = v430(tc("out float a[][20]; out vec3 b[];", "a[gl_InvocationID][gl_PrimitiveID] = 1.0; b[gl_InvocationID] = vec3(2.0);")), .e = v430(te("in float a[][20]; in vec3 b[];", "gl_Position.xyz += a[0][gl_PrimitiveID] * b[1];")));
    // Geometry shader and fragment shader behind the evaluation shader
    TESS(2, .c = kTc, .e = te("out vec2 t; out float s[3];", "t = gl_TessCoord.xy; s[gl_PrimitiveID] = 1.0;"), .f = kT4 + "in vec2 t; in float s[3]; out vec4 c; void main() { c = vec4(t, s[1], s[2]); }");
    TESS(2, .c = kTc, .e = te("out vec2 t;", "t = gl_TessCoord.xy;"),
         .g = kT4 + "layout(triangles) in; layout(triangle_strip, max_vertices = 3) out; in vec2 t[]; out vec2 u; void main() { for (int i = 0; i < 3; ++i) { u = t[i]; gl_Position = gl_in[i].gl_Position; EmitVertex(); } }",
         .f = kT4 + "in vec2 u; out vec4 c; void main() { c = u.xyxy; }");
    // Many scalars share slots
    std::string d1, d2, w, r;
    for (int i = 0; i < 60; ++i) {
        const std::string n = "s" + std::to_string(i);
        d1 += "out float " + n + "[];", d2 += "in float " + n + "[];", w += n + "[gl_InvocationID] = " + std::to_string(i) + ".0;", r += "gl_Position.x += " + n + "[1];";
    }
    TESS(2, .c = tc(d1, w), .e = te(d2, r));
}
