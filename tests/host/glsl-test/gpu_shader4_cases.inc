// GL_EXT_gpu_shader4 cases for glsl_test.cc: GLSL 1.10 / 1.20 with the 1.30 integer types, operators, varyings and
// the texture functions under their EXT names
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

static void run_gpu_shader4() {
    using A = std::array<float, 4>;
    Options o;
    o.max_version = 130;
    o.texture_array = true;
    const std::string h = "#version 120\n#extension GL_EXT_gpu_shader4 : require\n";
    // ---- accepted with the extension, rejected without it ----
    struct N { const char* src; bool ok; };
    const N fs_cases[] = {
        {"void main() { unsigned int a = 7u; uint b = a % 3u; uvec2 c = uvec2(b << 2u, ~a); gl_FragColor = vec4(c, a & b, a | 8u); }", true},
        {"void main() { int a = 7; gl_FragColor = vec4(a % 3, a << 1, a >> 1, a ^ 2); }", true},
        {"flat varying ivec2 v; void main() { gl_FragColor = vec4(v, 0.0, 1.0); }", true},
        {"varying ivec2 v; void main() { gl_FragColor = vec4(v, 0.0, 1.0); }", false}, // integer inputs must be flat
        {"noperspective varying vec2 v; centroid varying vec2 w; void main() { gl_FragColor = vec4(v, w); }", true},
        {"varying out vec4 c; void main() { c = vec4(1.0); }", true},
        {"varying out uvec4 c; void main() { c = uvec4(1u); }", true},
        {"out vec4 c; void main() { c = vec4(1.0); }", true},
        {"V:out vec4 c; void main() { gl_Position = vec4(0.0); }", false},
        {"uniform isampler2D s; void main() { ivec4 t = texture2D(s, vec2(0.0)); gl_FragColor = vec4(t); }", true},
        {"uniform usampler2DRect s; void main() { uvec4 t = texelFetch2DRect(s, ivec2(1)); gl_FragColor = vec4(t); }", true},
        {"uniform samplerCubeShadow s; void main() { gl_FragColor = shadowCube(s, vec4(0.0)); }", true},
        {"uniform sampler2DArray s; void main() { gl_FragColor = texture2DArray(s, vec3(0.0)) + texture2DArrayLod(s, vec3(0.0), 1.0); }", true},
        {"void main() { gl_FragColor = vec4(truncate(-1.5), round(2.6), float(gl_PrimitiveID), 1.0); }", true},
        {"uniform sampler2D s; void main() { gl_FragColor = texture2DLod(s, vec2(0.0), 1.0); }", true}, // explicit LOD in any stage
        {"#if GL_EXT_gpu_shader4 != 1\n#error\n#endif\nvoid main() { gl_FragColor = vec4(1u); }", true},
        {"unsigned float a;", false},
        {"uniform sampler2D s; void main() { gl_FragColor = texelFetch(s, ivec2(0), 0); }", false}, // 1.30 names stay 1.30
    };
    for (const N& c : fs_cases) { // "V:" vertex shaders
        const bool v = !std::strncmp(c.src, "V:", 2);
        const Stage st = v ? Stage::kVertex : Stage::kFragment;
        const std::string fs = h + (c.src + (v ? 2 : 0));
        Shader sh;
        const bool ok = compile(st, fs.data(), fs.size(), o, sh);
        CHECK(ok == c.ok, "gpu_shader4 '%s': %s", c.src, L(sh.log));
        if (!c.ok) continue;
        const std::string plain = std::string("#version 120\n") + c.src;
        Shader sp;
        CHECK(!compile(st, plain.data(), plain.size(), o, sp), "gpu_shader4 needs the extension: '%s'", c.src);
    }
    {
        const std::string vs = h + "flat varying int id; void main() { gl_Position = vec4(0.0); id = gl_VertexID + gl_InstanceID; }";
        Shader sh;
        CHECK(compile(Stage::kVertex, vs.data(), vs.size(), o, sh), "gpu_shader4 VS built-ins: %s", L(sh.log));
        Options no;
        no.max_version = 120;
        Shader sn;
        const std::string e = h + "void main() {}";
        CHECK(!compile(Stage::kFragment, e.data(), e.size(), no, sn), "gpu_shader4 without integer support must be refused");
    }
    // ---- the EXT names compute what the GLSL 1.30 functions do ----
    struct Pair { const char* name; const char* g4; const char* v130; std::function<void(Run&)> setup; };
    const Pair pairs[] = {
        {"fetch", "uniform isampler2D s;\nuniform usampler2DArray t;\nuniform int l;\nvoid main() { ivec4 a = texelFetch2D(s, ivec2(3, 4), l + 1); uvec4 b = texelFetch2DArrayOffset(t, ivec3(3, 4, 2), 0, ivec2(-1, 2)); gl_FragColor = vec4(a.xw, b.xy); }",
         "uniform isampler2D s;\nuniform usampler2DArray t;\nuniform int l;\nout vec4 o;\nvoid main() { ivec4 a = texelFetch(s, ivec2(3, 4), l + 1); uvec4 b = texelFetchOffset(t, ivec3(3, 4, 2), 0, ivec2(-1, 2)); o = vec4(a.xw, b.xy); }",
         [](Run& r) { r.set("l", {1}); }},
        {"size", "uniform sampler2D s; uniform sampler1DArray t; uniform sampler2DRect u; void main() { gl_FragColor = vec4(textureSize2D(s, 1), textureSize1DArray(t, 0).y, textureSize2DRect(u).x); }",
         "uniform sampler2D s; uniform sampler1DArray t; uniform sampler2DRect u; out vec4 o; void main() { o = vec4(textureSize(s, 1), textureSize(t, 0).y, textureSize(u).x); }", nullptr},
        {"offset", "uniform sampler2D s; uniform vec2 c; void main() { gl_FragColor = texture2DOffset(s, c, ivec2(1, -2)) + texture2DLodOffset(s, c, 1.0, ivec2(3, 0)); }",
         "uniform sampler2D s; uniform vec2 c; out vec4 o; void main() { o = textureOffset(s, c, ivec2(1, -2)) + textureLodOffset(s, c, 1.0, ivec2(3, 0)); }",
         [](Run& r) { r.set("c", {0.25f, 0.75f}); }},
        {"proj_grad", "uniform sampler2D s; uniform vec3 c; void main() { gl_FragColor = texture2DProjGrad(s, c, vec2(0.1), vec2(0.0)) + texture2DProjGradOffset(s, c, vec2(0.1), vec2(0.0), ivec2(1)); }",
         "uniform sampler2D s; uniform vec3 c; out vec4 o; void main() { o = textureProjGrad(s, c, vec2(0.1), vec2(0.0)) + textureProjGradOffset(s, c, vec2(0.1), vec2(0.0), ivec2(1)); }",
         [](Run& r) { r.set("c", {0.5f, 0.25f, 2.0f}); }},
        {"grad3", "uniform sampler3D s; uniform vec3 c; void main() { gl_FragColor = texture3DGrad(s, c, vec3(0.1, 0.0, 0.0), vec3(0.0, 0.2, 0.0)); }",
         "uniform sampler3D s; uniform vec3 c; out vec4 o; void main() { o = textureGrad(s, c, vec3(0.1, 0.0, 0.0), vec3(0.0, 0.2, 0.0)); }",
         [](Run& r) { r.set("c", {0.5f, 0.25f, 0.125f}); }},
        {"shadow", "uniform samplerCubeShadow s; uniform vec4 c; void main() { gl_FragColor = vec4(shadowCube(s, c).x, shadowCubeGrad(s, c, vec3(0.1), vec3(0.2)).x, 0.0, 1.0); }",
         "uniform samplerCubeShadow s; uniform vec4 c; out vec4 o; void main() { o = vec4(texture(s, c), textureGrad(s, c, vec3(0.1), vec3(0.2)), 0.0, 1.0); }",
         [](Run& r) { r.set("c", {0.5f, -0.25f, 1.0f, 0.5f}); }},
        {"int_old_names", "uniform usampler2D s; uniform vec2 c; void main() { uvec4 t = texture2D(s, c) + texture2DLod(s, c, 2.0); gl_FragColor = vec4(t); }",
         "uniform usampler2D s; uniform vec2 c; out vec4 o; void main() { uvec4 t = texture(s, c) + textureLod(s, c, 2.0); o = vec4(t); }",
         [](Run& r) { r.set("c", {0.5f, 0.5f}); }},
        {"int_ops", "uniform int a, b; void main() { unsigned int u = uint(a); gl_FragColor = vec4(a % b, (a << 2) ^ b, float(u >> 1u), float(~u & 15u)); }",
         "uniform int a, b; out vec4 o; void main() { uint u = uint(a); o = vec4(a % b, (a << 2) ^ b, float(u >> 1u), float(~u & 15u)); }",
         [](Run& r) { r.set("a", {13}), r.set("b", {5}); }},
    };
    for (const Pair& c : pairs) {
        Run g, v;
        const bool ok = g.build(kPassVs, h + c.g4, o);
        CHECK(ok, "gpu_shader4 %s build", c.name);
        if (!ok || !c.v130) continue;
        CHECK(v.build(kPassVs, std::string("#version 130\n") + c.v130, o), "gpu_shader4 %s 1.30 build", c.name);
        if (!v.ok) continue;
        if (c.setup) c.setup(g), c.setup(v);
        CHECK(g.exec() && v.exec() && near4(g.color, v.color, 0), "gpu_shader4 %s: (%g %g %g %g), 1.30 (%g %g %g %g)", c.name, g.color[0], g.color[1],
              g.color[2], g.color[3], v.color[0], v.color[1], v.color[2], v.color[3]);
    }
    // ---- results of the generated code ----
    {
        Run r;
        const std::string vs = h + "attribute vec4 pos; flat varying ivec2 v; void main() { gl_Position = pos; v = ivec2(gl_VertexID, 7); }";
        const std::string fs = h + "flat varying ivec2 v; varying out vec4 c; void main() { c = vec4(v, truncate(-2.75), float(9u % 4u)); }";
        CHECK(r.build(vs, fs, o) && r.exec() && near4(r.color, A{5, 7, -2, 1}, 0), "gpu_shader4 varyings: (%g %g %g %g)", r.color[0], r.color[1],
              r.color[2], r.color[3]);
    }
}
