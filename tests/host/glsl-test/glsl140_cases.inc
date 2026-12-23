// GLSL 1.40 cases for glsl_test.cc
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

static void run_140() {
    Options compat, core, old;
    compat.max_version = core.max_version = 140, old.max_version = 130;
    core.compat = false;
    for (Options* o : {&compat, &core, &old}) o->instancing = o->uniform_blocks = o->texture_array = true;
    struct Case {
        Stage st;
        const char* src;
        bool in_compat, in_core;
    };
    const Stage V = Stage::kVertex, F = Stage::kFragment;
    const Case cases[] = {
        {F, "#version 140\nuniform samplerBuffer s;\nout vec4 c;\nvoid main() { c = texelFetch(s, 3) * float(textureSize(s)); }", true, true},
        {F, "#version 140\nuniform isamplerBuffer s;\nuniform usamplerBuffer t;\nout ivec4 c;\nvoid main() { c = texelFetch(s, 3) + ivec4(texelFetch(t, 1)); }", true, true},
        {F, "#version 140\nuniform samplerBuffer s;\nout vec4 c;\nvoid main() { c = texelFetch(s, 3, 0); }", false, false},
        {F, "#version 140\nuniform samplerBuffer s;\nout vec4 c;\nvoid main() { c = texture(s, 0.5); }", false, false},
        {F, "#version 130\nuniform samplerBuffer s;\nvoid main() { gl_FragColor = texelFetch(s, 3); }", false, false},
        {F, "#version 140\nuniform sampler2DRect s;\nuniform isampler2DRect t;\nout vec4 c;\nvoid main() { c = texture(s, vec2(1.0)) + vec4(texelFetch(t, ivec2(1))); }", true, true},
        {F, "#version 140\nuniform usampler2DRect t;\nout uvec4 c;\nvoid main() { c = texture(t, vec2(1.0)) + uvec4(textureSize(t), 0, 0); }", true, true},
        {V, "#version 140\nin vec4 p;\nlayout(std140) uniform B { mat4 m; vec4 d[2]; };\nvoid main() { gl_Position = m * p + d[gl_InstanceID]; }", true, true},
        {V, "#version 140\nlayout(row_major) uniform;\nuniform B { mat4 m; } b;\nin vec4 p;\nvoid main() { gl_Position = b.m * p; }", true, true},
        {V, "#version 130\nuniform B { mat4 m; };\nvoid main() { gl_Position = m * gl_Vertex; }", false, false},
        {V, "#version 140\nvoid main() { gl_Position = gl_ModelViewProjectionMatrix * gl_Vertex; }", true, false},
        {V, "#version 140\nvoid main() { gl_Position = ftransform(); }", true, false},
        {V, "#version 140\nvoid main() { gl_Position = vec4(gl_MaxTextureCoords); }", true, false},
        {V, "#version 140\nvoid main() { gl_Position = vec4(gl_MaxClipDistances); gl_ClipVertex = vec4(1.0); }", true, false},
        {V, "#version 140\nvoid main() { gl_Position = vec4(gl_DepthRange.near); gl_ClipDistance[0] = 1.0; gl_PointSize = 2.0; }", true, true},
        {V, "#version 120\nvoid main() { gl_Position = ftransform(); gl_TexCoord[0] = gl_MultiTexCoord0; }", true, true},
        {F, "#version 140\nvoid main() { gl_FragColor = gl_Color; }", true, false},
        {F, "#version 140\nvoid main() { gl_FragColor = vec4(1.0); }", true, true},
        {F, "#version 140\n#extension GL_ARB_compatibility : require\nvoid main() { gl_FragColor = gl_TexCoord[0]; }", true, false},
        {F, "#version 140\n#ifndef GL_ARB_compatibility\n#error no\n#endif\nvoid main() { gl_FragColor = vec4(1.0); }", true, false},
        {F, "#version 140\n#extension GL_ARB_uniform_buffer_object : disable\nuniform B { vec4 c; };\nvoid main() { gl_FragColor = c; }", true, true},
        {F, "#version 150\nvoid main() { gl_FragColor = vec4(1.0); }", false, false},
        {F, "#version 140\nuniform sampler2DRect s;\nuniform ivec2 i;\nout vec4 c;\nvoid main() { c = texelFetchOffset(s, ivec2(1), i); }", false, false},
        {V, "#version 100\n#extension GL_EXT_draw_instanced : require\nattribute vec4 p;\nvoid main() { gl_Position = p + vec4(float(gl_InstanceIDEXT)); }", true, true},
        {V, "#version 100\n#extension GL_ARB_draw_instanced : require\nattribute vec4 p;\nvoid main() { gl_Position = p; }", false, false},
        {V, "#version 140\n#extension GL_EXT_draw_instanced : require\nin vec4 p;\nvoid main() { gl_Position = p + vec4(gl_InstanceIDEXT); }", true, true},
        {F, "#version 140\n#extension GL_ARB_shader_precision : require\nvoid main() { }", false, false},
    };
    for (const Case& c : cases) {
        for (int k = 0; k < 2; ++k) {
            Shader sh;
            const bool ok = compile(c.st, c.src, strlen(c.src), k ? core : compat, sh);
            CHECK(ok == (k ? c.in_core : c.in_compat), "%s context, expected %d:\n%s\n%s", k ? "core" : "compatibility",
                  k ? c.in_core : c.in_compat, c.src, L(sh.log));
        }
        Shader sh;
        if (strstr(c.src, "#version 140")) CHECK(!compile(c.st, c.src, strlen(c.src), old, sh), "1.40 accepted with a limit of 1.30");
    }
    // buffer samplers fetch from a 1D target without levels
    const char* vs = "#version 140\nin vec4 p;\nvoid main() { gl_Position = p; }";
    Shader a, b;
    Program p;
    CHECK(compile(V, vs, strlen(vs), core, a) && compile(F, cases[0].src, strlen(cases[0].src), core, b) && link(a, b, nullptr, 0, p), "link: %s", L(p.log));
    CHECK(p.samplers.size() == 1 && p.samplers[0].buffer && p.samplers[0].target == TexTarget::kBuffer, "buffer sampler reflection");
    CHECK(p.uniforms.size() == 1 && p.uniforms[0].type == GlType::kSamplerBuffer, "buffer sampler type");
    // texelFetchOffset of a rectangle texture has no lod: the offset is the third argument (fetches return coordinates)
    {
        Run r;
        const char* fs = "#version 140\nuniform isampler2DRect t;\nout vec4 c;\nvoid main() { c = vec4(texelFetchOffset(t, ivec2(1, 1), ivec2(1, -1))); }";
        CHECK(r.build(vs, fs, core) && r.exec() && r.color[0] == 2.0f && r.color[1] == 0.0f, "rect texelFetchOffset: (%g %g)", r.color[0], r.color[1]);
    }
    {
        Options pr = core;
        pr.shader_precision = true;
        const char* fs = "#version 140\n#extension GL_ARB_shader_precision : require\n#if GL_ARB_shader_precision != 1\n#error\n#endif\nout vec4 c;\nvoid main() { c = vec4(1.0); }";
        Shader sh;
        CHECK(compile(F, fs, strlen(fs), pr, sh), "GL_ARB_shader_precision: %s", L(sh.log));
    }
    // a uniform with an initializer stays active unread
    {
        const char* fs = "#version 140\nuniform float u = 2.0;\nuniform vec2 w[3] = vec2[3](vec2(1.0), vec2(2.0), vec2(3.0));\nout vec4 c;\nvoid main() { c = vec4(1.0); }";
        Shader x, y;
        Program q;
        CHECK(compile(V, vs, strlen(vs), core, x) && compile(F, fs, strlen(fs), core, y) && link(x, y, nullptr, 0, q), "link: %s", L(q.log));
        CHECK(q.uniforms.size() == 2, "initialized uniforms: %zu active", static_cast<size_t>(q.uniforms.size()));
    }
}
