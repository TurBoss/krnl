// GLSL 1.30 cases for glsl_test.cc
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

static void run_130() {
    using A = std::array<float, 4>;
    Options o;
    o.max_version = 130;
    const std::string h = "#version 130\n";
    // ---- constant folding: every expression must fold (const initializer) and give 1.0 ----
    const char* folds[] = {
        "7 % 3 == 1", "7u % 3u == 1u", "(1 << 4) == 16", "(-16 >> 2) == -4", "(0xfffffff0u >> 4u) == 0x0fffffffu",
        "(12 & 10) == 8", "(12 | 3) == 15", "(12 ^ 10) == 6", "~0 == -1", "~0u == 0xffffffffu", "uint(-1) == 4294967295u",
        "int(3000000000u) == -1294967296", "float(4294967295u) == 4294967296.0", "uint(3.7) == 3u", "uint(true) == 1u", "bool(2u)",
        "4000000000u > 5u", "4000000000u / 2u == 2000000000u", "max(4000000000u, 5u) == 4000000000u", "min(-1, 5) == -1",
        "clamp(9, 0, 4) == 4", "clamp(9u, 2u, 4u) == 4u", "abs(-3) == 3", "sign(-3) == -1", "trunc(-1.7) == -1.0",
        "roundEven(2.5) == 2.0", "roundEven(3.5) == 4.0", "round(2.6) == 3.0", "isnan(0.0) == false", "isinf(1.0) == false",
        "mix(1.0, 2.0, true) == 2.0", "all(equal(mix(vec2(1.0), vec2(2.0), bvec2(false, true)), vec2(1.0, 2.0)))",
        "all(lessThan(uvec2(1u, 2u), uvec2(4000000000u)))", "all(equal(ivec3(1, 2, 3) << 1, ivec3(2, 4, 6)))",
        "all(equal(ivec2(8, 9) >> uvec2(1u, 2u), ivec2(4, 2)))", "all(equal(7 & ivec2(3, 8), ivec2(3, 0)))",
        "abs(sinh(1.0) - 1.1752012) < 1e-5", "abs(cosh(1.0) - 1.5430806) < 1e-5", "abs(tanh(0.5) - 0.46211716) < 1e-5",
        "abs(asinh(-2.0) + 1.4436355) < 1e-5", "abs(acosh(2.0) - 1.3169579) < 1e-5", "abs(atanh(0.5) - 0.54930614) < 1e-5",
        "tanh(100.0) == 1.0", "tanh(-100.0) == -1.0", "1 + 2u * 0 == 1 || true", "gl_MaxClipDistances >= 6",
        "gl_MaxVaryingComponents >= 32", "gl_MinProgramTexelOffset <= -8", "gl_MaxProgramTexelOffset >= 7", "__VERSION__ == 130",
        "3u * 1.5 == 4.5", "vec2(1.0) * 2u == vec2(2.0)", "(true ? 1.0 : 2) == 1.0", "0x7fffffff + 1 < 0", "1u - 2u == 0xffffffffu",
        "010u == 8u", "ivec2(1u, 2.5) == ivec2(1, 2)", "uvec2(ivec2(-1)).x == 0xffffffffu",
    };
    for (const char* e : folds) {
        const std::string fs = h + "const bool c = " + e + ";\nconst float f = float(c);\nuniform float u = f;\nvoid main() { gl_FragColor = vec4(u); }";
        Run r;
        const bool bad = std::string(e).find("2u * 0") != std::string::npos; // int and uint do not mix
        Shader sh;
        const bool ok = compile(Stage::kFragment, fs.data(), fs.size(), o, sh);
        CHECK(ok != bad, "130 fold '%s': %s", e, L(sh.log));
        if (bad || !ok) continue;
        CHECK(r.build(kPassVs, fs, o) && r.exec() && r.color[0] == 1.0f, "130 fold '%s' = %g", e, r.color[0]);
    }
    // ---- the same expressions on uniforms, evaluated by the generated code ----
    const RtCase cases[] = {
        {"int_ops", nullptr, "uniform int a, b; uniform uint c, d; out vec4 o;\n"
         "void main() { int x = a; x %= b; x <<= 3; x |= 1; uint y = c; y >>= d; y ^= 1u; y &= 0xffu; o = vec4(x, y, ~a, -a % 1); }",
         A{17, 254, -18, 0}, 0, [](Run& r) { r.set("a", {17}), r.set("b", {5}), r.set("c", {0}), r.set("d", {4});
             uint32_t u, e; find_uniform(r.p, "c", 1, u, e); r.cbuf[1][r.p.uniforms[u].offset[1]] = 0xffffffffu;
             find_uniform(r.p, "d", 1, u, e); r.cbuf[1][r.p.uniforms[u].offset[1]] = 4; }},
        {"switch_chain", nullptr, "uniform int s;\nout vec4 o;\nfloat f(int x) { switch (x) { case 0: return 1.0; case 1: case 2: return 2.0; default: return 3.0; } }\n"
         "void main() { o = vec4(f(s), f(s + 1), f(s + 2), f(s + 3)); }", A{1, 2, 2, 3}, 0, nullptr},
        {"switch_fall", nullptr, "uniform int s;\nout vec4 o;\n"
         "float f(int x) { float r = 0.0; switch (x) { case 0: r += 1.0; case 1: r += 10.0; if (x == 1) break; r += 100.0; break; default: r = 5.0; case 7: r += 0.5; } return r; }\n"
         "void main() { o = vec4(f(s), f(s + 1), f(s + 2), f(s + 7)); }", A{111, 10, 5.5f, 0.5f}, 0, nullptr},
        {"switch_default_first", nullptr, "uniform int s;\nout vec4 o;\n"
         "float f(int x) { float r = 0.0; switch (x) { default: r += 1.0; case 1: r += 10.0; break; case 2: r += 100.0; } return r; }\n"
         "void main() { o = vec4(f(s), f(s + 1), f(s + 2), 0.0); }", A{11, 10, 100, 0}, 0, nullptr},
        {"switch_in_loop", nullptr, "uniform int s;\nout vec4 o;\nvoid main() { float a = 0.0, b = 0.0, c = 0.0; int n = 0;\n"
         "for (int i = s; i < 10; i++) { n++; switch (i) { case 1: continue; case 2: a += 1.0; case 3: if (i == 3) continue; b += 1.0; break; case 8: c += 1.0; break; default: a += 10.0; } if (i == 8) break; c += 100.0; }\n"
         "o = vec4(a, b, c, n); }", A{51, 1, 601, 9}, 0, nullptr},
        {"loop_in_switch", nullptr, "uniform int s;\nout vec4 o;\nvoid main() { float a = 0.0; switch (s) { case 0: for (int i = 0; i < 5; i++) { if (i == 1) continue; if (i == 3) break; a += 1.0; } a += 10.0; case 4: a += 100.0; break; case 5: a = -1.0; }\n"
         "o = vec4(a); }", A{112, 112, 112, 112}, 0, nullptr},
        {"nested_switch", nullptr, "uniform int s;\nout vec4 o;\nvoid main() { float a = 0.0; for (int i = s; i < 4; ++i) { switch (i) { case 0: switch (i + 1) { case 1: a += 1.0; if (a > 100.0) break; a += 1.0; default: if (i == 0) continue; } a += 1000.0; case 2: a += 10.0; } a += 100.0; } o = vec4(a); }",
         A{312, 312, 312, 312}, 0, nullptr},
        {"switch_return_fall", nullptr, "uniform int s;\nout vec4 o;\nfloat f(int x) { switch (x) { case 0: if (s == 0) return 4.0; case 1: return 5.0; } return 6.0; }\n"
         "void main() { o = vec4(f(s), f(s + 1), f(s + 2), 0.0); }", A{4, 5, 6, 0}, 0, nullptr},
        {"switch_uint_discard", nullptr, "uniform uint s;\nout vec4 o;\nvoid main() { o = vec4(1.0); switch (s) { case 1u: discard; case 0u: { o = vec4(2.0); break; } } }", A{2, 2, 2, 2}, 0, nullptr},
        {"modf", nullptr, "uniform float f;\nout vec4 o;\nvoid main() { vec2 a[2]; int i = int(f) + 1; vec2 r = modf(vec2(f - 1.25, 2.5), a[i]); o = vec4(r, a[1]); }", A{-0.25f, 0.5f, -1, 2}, 0, nullptr},
        {"mix_sel", nullptr, "uniform float f;\nout vec4 o;\nvoid main() { o = mix(vec4(1.0), vec4(2.0, 3.0, 4.0, 5.0), lessThan(vec4(f), vec4(1.0, 0.0, 1.0, -1.0))); }", A{2, 1, 4, 1}, 0, nullptr},
        {"uint_minmax", nullptr, "uniform uint u;\nout vec4 o;\nvoid main() { uint big = u - 1u; o = vec4(max(big, 1u) == big, min(big, 1u), clamp(big, 2u, 3u), big > 5u); }", A{1, 1, 3, 1}, 0, nullptr},
        {"fetch", nullptr, "uniform isampler2D s;\nuniform usampler2DArray t;\nuniform int l;\nout vec4 o;\nvoid main() { ivec4 a = texelFetch(s, ivec2(3, 4), l + 1); uvec4 b = texelFetchOffset(t, ivec3(3, 4, 2), 0, ivec2(-1, 2)); o = vec4(a.xw, b.xy); }", A{3, 1, 2, 6}, 0, nullptr},
        {"size", nullptr, "uniform sampler1DArray s;\nuniform sampler3D t;\nuniform int l;\nout vec4 o;\nvoid main() { o = vec4(textureSize(s, l + 1), textureSize(t, l).xz); }", A{32, 5, 64, 5}, 0, nullptr},
        {"tex_offset", nullptr, "uniform sampler2D s;\nuniform float f;\nout vec4 o;\nvoid main() { o = vec4(textureLodOffset(s, vec2(f), 1.0, ivec2(1, -1)).xy, textureGradOffset(s, vec2(f), vec2(0.0), vec2(0.0), ivec2(2)).xy); }",
         A{1 / 32.f, -1 / 16.f, 2 / 64.f, 2 / 32.f}, 0, nullptr},
        {"tex_offset_bias", nullptr, "uniform sampler2D s;\nuniform float f;\nout vec4 o;\nvoid main() { o = vec4(textureLodOffset(s, vec2(f), 1.0, ivec2(1, -1)).xy, textureGradOffset(s, vec2(f), vec2(0.0), vec2(0.0), ivec2(2)).xy); }",
         A{1 / 16.f, -1 / 8.f, 2 / 64.f, 2 / 32.f}, 0, [](Run& r) { r.sampler_lod(1.0f, -1000.0f, 1000.0f); }},
        {"tex_offset_min", nullptr, "uniform sampler2D s;\nuniform float f;\nout vec4 o;\nvoid main() { o = vec4(textureLodOffset(s, vec2(f), 1.0, ivec2(1, -1)).xy, textureGradOffset(s, vec2(f), vec2(0.0), vec2(0.0), ivec2(2)).xy); }",
         A{1 / 8.f, -1 / 4.f, 2 / 8.f, 2 / 4.f}, 0, [](Run& r) { r.sampler_lod(0.0f, 3.0f, 1000.0f); }},
        {"tex_offset_max", nullptr, "uniform sampler2D s;\nuniform float f;\nout vec4 o;\nvoid main() { o = vec4(textureLodOffset(s, vec2(f), 1.0, ivec2(1, -1)).xy, textureGradOffset(s, vec2(f), vec2(0.0), vec2(0.0), ivec2(2)).xy); }",
         A{1 / 64.f, -1 / 32.f, 2 / 64.f, 2 / 32.f}, 0, [](Run& r) { r.sampler_lod(0.0f, -1000.0f, 0.0f); }},
        {"tex_proj", nullptr, "uniform sampler2DShadow s;\nuniform sampler1DShadow t;\nuniform float f;\nout vec4 o;\nvoid main() { o = vec4(textureProj(s, vec4(2.0, 4.0, 6.0, f + 2.0)), texture(t, vec3(f + 3.0, 9.0, 1.0)), textureProjGrad(s, vec4(2.0, 4.0, 6.0, f + 2.0), vec2(0.0), vec2(0.0)), 1.0); }",
         A{1, 3, 1, 1}, 0, nullptr},
        {"flat_int", "#version 130\nuniform int s;\nflat out ivec2 a;\nflat out uint b[2];\nout float gl_ClipDistance[3];\nvoid main() { gl_Position = vec4(0.0); a = ivec2(s - 7, gl_VertexID); b[0] = 4000000000u; b[1] = 3u;\n"
         "for (int i = 0; i < 3; ++i) gl_ClipDistance[i] = float(i) + 0.5; }",
         "flat in ivec2 a;\nflat in uint b[2];\nout vec4 o;\nin float gl_ClipDistance[3];\nvoid main() { o = vec4(a, b[0] / 1000000000u + b[1], gl_ClipDistance[2]); }", A{-7, 5, 7, 2.5f}, 0, nullptr},
        {"const_in", nullptr, "uniform float f;\nout vec4 o;\nfloat g(const in float x, in highp float y, out mediump int z) { z = 3; return x + y; }\nvoid main() { int z; precision highp float; float r = g(f + 1.0, 2, z); o = vec4(r, z, 0.0, 1.0); }", A{3, 3, 0, 1}, 0, nullptr},
        {"paste", nullptr, "#define J(a, b) a ## b\n#define V 3\nuniform float ab;\nout vec4 o;\nvoid main() { float J(x, y) = J(1, 2.0) + float(J(0x1, fu)); o = vec4(xy, ab, V, 1.0); }", A{43, 0, 3, 1}, 0, nullptr},
        // division and remainder by powers of two truncate toward zero, per lane divisors, unsigned up to 2^31
        {"pow2_div_mod", nullptr, "uniform ivec4 a;\nout vec4 o;\nvoid main() { ivec4 q = a / ivec4(4, 1, 8, 1073741824), r = a % ivec4(4, 1, 8, 2);\n"
         "uvec4 u = uvec4(a), uq = u / uvec4(16u, 1u, 2147483648u, 4u), ur = u % uvec4(16u, 1u, 2147483648u, 4u);\n"
         "o = vec4(q == ivec4(-1, -7, 0, 0), r == ivec4(-3, 0, -7, -1), uq == uvec4(0x0fffffffu, 0xfffffff9u, 1u, 0x3ffffffdu), ur == uvec4(9u, 0u, 0x7ffffff9u, 3u)); }",
         A{1, 1, 1, 1}, 0, [](Run& r) { r.set("a", {-7, -7, -7, -9}); }},
    };
    for (const RtCase& c : cases) {
        Run r;
        const bool ok = r.build(c.vs ? c.vs : kPassVs, h + c.fs, o);
        CHECK(ok, "130 %s build", c.name);
        if (!ok) continue;
        if (c.setup) c.setup(r);
        const char* err = nullptr;
        CHECK(validate(r.p.vs, &err) && validate(r.p.fs, &err), "130 %s invalid IR %s", c.name, err ? err : "");
        const bool ran = r.exec();
        CHECK(ran && near4(r.color, c.expect, c.tol), "130 %s: got (%g %g %g %g)", c.name, r.color[0], r.color[1], r.color[2], r.color[3]);
    }
    // ---- accepted and rejected fragment shaders; with "V:" vertex shaders ----
    struct N { const char* src; bool ok; };
    const N checks[] = {
        {"out vec4 c; void main() { c = vec4(1); }", true},
        {"out vec4 c; void main() { c = vec4(1); gl_FragColor = c; }", false},
        {"out mat2 c; void main() { }", false},
        {"in int i; void main() { }", false},
        {"flat in int i; void main() { gl_FragColor = vec4(i); }", true},
        {"varying int i; void main() { }", false},
        {"flat varying float i; void main() { }", false},
        {"void main() { int i = 1u; }", false},
        {"void main() { uint i = 1; }", false},
        {"void main() { float f = 1u; vec2 v = uvec2(1u); }", true},
        {"void main() { int i = 5 % 2u; }", false},
        {"void main() { int i = 5 << 2u; }", true},
        {"void main() { ivec2 i = 5 << ivec2(1); }", false},
        {"void main() { float f = 1.0; f %= 2.0; }", false},
        {"void main() { bool b = ~true; }", false},
        {"void main() { switch (1.0) { case 1: ; } }", false},
        {"void main() { switch (1) { case 1: } }", false},
        {"void main() { switch (1) { case 1u: ; } }", false},
        {"void main() { switch (1) { case 1: case 1: ; } }", false},
        {"void main() { switch (1) { int x; case 1: ; } }", false},
        {"void main() { switch (1) { case 1: if (true) { case 2: ; } } }", false},
        {"void main() { switch (1) { case 1: continue; } }", false},
        {"void main() { switch (1) { } }", true},
        {"uniform sampler2D s; uniform ivec2 o; void main() { gl_FragColor = textureOffset(s, vec2(0.0), o); }", false},
        {"uniform sampler2D s; void main() { gl_FragColor = textureOffset(s, vec2(0.0), ivec2(1), 0.5); }", true},
        {"uniform samplerCube s; void main() { gl_FragColor = textureOffset(s, vec3(0.0), ivec2(1)); }", false},
        {"uniform isampler2D s; void main() { gl_FragColor = texture2D(s, vec2(0.0)); }", false},
        {"uniform isampler2D s; void main() { vec4 v = texture(s, vec2(0.0)); }", true},
        {"uniform sampler2DArrayShadow s; void main() { float f = texture(s, vec4(0.0)); }", true},
        {"uniform sampler2DArrayShadow s; void main() { float f = texture(s, vec4(0.0), 1.0); }", false},
        {"uniform samplerCubeShadow s; void main() { float f = texture(s, vec4(0.0), 1.0); }", true},
        {"void main() { gl_ClipDistance[0] = 1.0; }", false},
        {"void main() { float x; modf(1.5, 2.0); }", false},
        {"void main() { float x; float y = modf(1.5, x); }", true},
        {"int common; void main() { }", false},
        {"int superp; void main() { }", false},
        {"uint f(uint x) { return x; } void main() { f(1); }", false},
        {"int highp; void main() { }", false},
        {"precision highp sampler2D; precision lowp int; void main() { }", true},
        {"void main() { int i = 0xffffffffffu; }", false},
        {"V:in vec4 p; out vec4 q; void main() { gl_Position = p; q = p; }", true},
        {"V:in ivec4 p; void main() { gl_Position = p; }", true},
        {"V:in bvec4 p; void main() { gl_Position = vec4(1.0); }", false},
        {"V:centroid in vec4 p; void main() { gl_Position = p; }", false},
        {"V:void main() { gl_Position = vec4(0.0); gl_VertexID = 1; }", false},
        {"V:uniform sampler2D s; void main() { gl_Position = texture(s, vec2(0.0)); }", true},
        {"V:uniform sampler2D s; void main() { gl_Position = texture(s, vec2(0.0), 1.0); }", false},
    };
    for (const N& n : checks) {
        const bool vs = n.src[0] == 'V' && n.src[1] == ':';
        const std::string src = h + (vs ? n.src + 2 : n.src);
        Shader sh, other;
        bool ok = compile(vs ? Stage::kVertex : Stage::kFragment, src.data(), src.size(), o, sh);
        CHECK(ok == n.ok, "130 '%s' %s\n%s", n.src, ok ? "compiled" : "failed", L(sh.log));
    }
    // Without the option 1.30 is refused, and earlier versions keep rejecting its constructs
    const char* old[] = {"#version 130\nvoid main() { }", "#version 120\nvoid main() { int i = 5 % 2; }", "void main() { uint i; }",
                         "#version 120\nout vec4 c;\nvoid main() { }", "#version 120\nvoid main() { float f = trunc(1.0); }"};
    for (const char* s : old) {
        Shader sh;
        Options d;
        if (s[9] == '2' || s[0] == 'v') d.max_version = 130;
        CHECK(!compile(Stage::kFragment, s, strlen(s), d, sh), "130 '%s' must fail", s);
    }
    // ---- linker ----
    struct K { const char *vs, *fs; bool ok; };
    const K links[] = {
        {"flat out vec4 a; void main() { gl_Position = a = vec4(0.0); }", "flat in vec4 a; void main() { gl_FragColor = a; }", true},
        {"flat out vec4 a; void main() { gl_Position = a = vec4(0.0); }", "in vec4 a; void main() { gl_FragColor = a; }", false},
        {"noperspective out vec4 a; void main() { gl_Position = a = vec4(0.0); }", "smooth in vec4 a; void main() { gl_FragColor = a; }", false},
        {"out vec4 a; void main() { gl_Position = a = vec4(0.0); }", "in vec3 a; void main() { gl_FragColor = vec4(a, 1.0); }", false},
        {"flat out vec4 gl_FrontColor; void main() { gl_Position = gl_FrontColor = vec4(0.0); }", "flat in vec4 gl_Color; void main() { gl_FragColor = gl_Color; }", true},
        {"flat out vec4 gl_FrontColor; void main() { gl_Position = gl_FrontColor = vec4(0.0); }", "void main() { gl_FragColor = gl_Color; }", false},
        {"void main() { gl_Position = vec4(0.0); }", "out vec4 a[8]; void main() { a[0] = vec4(0.0); }", true},
        {"void main() { gl_Position = vec4(0.0); }", "out vec4 a[8]; out vec4 b; void main() { a[0] = b = vec4(0.0); }", false},
    };
    for (const K& k : links) {
        Shader a, b;
        Program p;
        const std::string v = h + k.vs, f = h + k.fs;
        const bool c = compile(Stage::kVertex, v.data(), v.size(), o, a) && compile(Stage::kFragment, f.data(), f.size(), o, b);
        CHECK(c, "130 link case '%s' compile %s%s", k.fs, L(a.log), L(b.log));
        if (c) CHECK(link(a, b, nullptr, 0, p) == k.ok, "130 link '%s' + '%s': %s", k.vs, k.fs, L(p.log));
    }
    // Fragment output locations
    {
        const std::string f = h + "out vec4 a, b;\nout ivec2 c[2];\nout vec4 unused;\nvoid main() { a = b = vec4(1.0); c[0] = c[1] = ivec2(2); }";
        Shader vs, fs;
        Program p;
        const AttribBinding bind[] = {{"b", 0}, {"c", 3}, {"nothing", 1}};
        const bool ok = compile_str(Stage::kVertex, kDefVs, vs) && compile_str(Stage::kFragment, f, fs) && link(vs, fs, nullptr, 0, p, bind, 3);
        CHECK(ok, "130 outputs: %s%s", L(fs.log), L(p.log));
        CHECK(find_frag_output(p, "a", 1) == 1 && find_frag_output(p, "b", 1) == 0 && find_frag_output(p, "c", 1) == 3 &&
                  find_frag_output(p, "c[1]", 4) == 4 && find_frag_output(p, "c[2]", 4) == -1 && find_frag_output(p, "unused", 6) == -1,
              "130 output locations");
        CHECK(p.color_outputs == 0x1b && p.int_outputs == 0x18, "130 masks %x %x", p.color_outputs, p.int_outputs);
        const AttribBinding clash[] = {{"a", 3}, {"c", 3}};
        CHECK(!link(vs, fs, nullptr, 0, p, clash, 2), "130 overlapping outputs must not link");
    }
    // More varyings than slots: components are packed
    {
        Run r;
        const bool ok = r.build(h + "out float a[40];\nflat out ivec3 b[6];\nuniform int z;\nvoid main() { gl_Position = vec4(0.0); for (int i = 0; i < 40; ++i) a[i] = float(i + z); for (int i = 0; i < 6; ++i) b[i] = ivec3(i, 2 * i, 3 * i); }",
                                h + "in float a[40];\nflat in ivec3 b[6];\nuniform int z;\nout vec4 o;\nvoid main() { float s = 0.0; for (int i = 0; i < 40; ++i) s += a[i]; o = vec4(s, a[37 + z], b[5]. yz); }", o);
        CHECK(ok && r.exec() && r.p.varying_vec4s <= o.max_varying_vec4s && near4(r.color, A{780, 37, 10, 15}, 0), "130 packing: %u slots (%g %g %g %g)",
              r.p.varying_vec4s, r.color[0], r.color[1], r.color[2], r.color[3]);
    }
}
