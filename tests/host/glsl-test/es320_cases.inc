// GLSL ES 3.20 (GL_ARB_ES3_2_compatibility): what compiles and links
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

static Options es32_options(uint32_t es) {
    Options o = es3_options(es);
    o.tessellation = o.gpu_shader5 = o.sample_shading = o.cube_array = true, o.max_samples = 8;
    return o;
}

static void run_es320() {
    const Stage V = Stage::kVertex, F = Stage::kFragment, G = Stage::kGeometry, TC = Stage::kTessCtrl, TE = Stage::kTessEval;
    const std::string e = "#version 320 es\n", n = "#version 310 es\n", p = "precision mediump float;\n";
    const std::string o = p + "out vec4 c; void main() { c = vec4(0); ", ov = "void main() { gl_Position = vec4(0); ";
    const std::string gs = "layout(triangles) in; layout(triangle_strip, max_vertices = 3) out; ";
    const std::string tc = "layout(vertices = 3) out; ", te = "layout(triangles, equal_spacing, ccw) in; ";
    const struct { Stage st; std::string src; uint32_t es; bool ok; int line; } t[] = {
#define E32(st, src, ok) {st, src, 320, ok, __LINE__}
        E32(F, e + o + "}", true), {F, e + o + "}", 310, false, __LINE__}, E32(F, "#version 320\n" + o + "}", false),
        E32(V, e + "#if __VERSION__ != 320\n#error\n#endif\n" + ov + "}", true),
        // Stages: geometry and tessellation from 3.20 on, without vertex streams and gl_PointSize
        E32(G, e + gs + "void main() { gl_Position = gl_in[0].gl_Position; gl_PrimitiveID = gl_PrimitiveIDIn + gl_InvocationID; gl_Layer = 0; EmitVertex(); EndPrimitive(); }", true),
        {G, n + gs + "void main() { EmitVertex(); }", 320, false, __LINE__}, E32(G, e + gs + "void main() { EmitStreamVertex(0); }", false),
        E32(G, e + gs + "layout(stream = 1) out vec4 s; void main() { EmitVertex(); }", false), E32(G, e + gs + "void main() { gl_PointSize = 1.0; EmitVertex(); }", false),
        E32(G, e + "layout(triangles, invocations = 4) in; layout(points, max_vertices = 1) out; in vec4 a[]; out vec4 b; void main() { b = a[gl_InvocationID % 3]; EmitVertex(); }", true),
        E32(TC, e + tc + "in vec4 a[]; out vec4 b[]; patch out vec4 q; void main() { b[gl_InvocationID] = a[gl_InvocationID] + gl_in[0].gl_Position; q = vec4(gl_PatchVerticesIn, gl_PrimitiveID, 0, 0); "
                       "gl_out[gl_InvocationID].gl_Position = vec4(0); gl_TessLevelOuter[0] = 1.0; gl_TessLevelInner[0] = 1.0; gl_BoundingBox[0] = vec4(-1); gl_BoundingBox[1] = vec4(1); barrier(); }", true),
        {TC, n + tc + "void main() {}", 320, false, __LINE__}, E32(V, e + "void main() { barrier(); }", false),
        E32(TE, e + te + "in vec4 b[]; patch in vec4 q; out vec4 d; void main() { d = b[0] * gl_TessCoord.x + q; gl_Position = gl_in[0].gl_Position * gl_TessLevelOuter[0]; }", true),
        E32(V, e + "out vec4 a[]; " + ov + "}", false), E32(G, e + gs + "in vec4 a[]; out vec4 b; void main() { b = a[0]; EmitVertex(); }", true),
        // Interface blocks in every stage; integer fragment inputs are flat, in blocks too
        E32(V, e + "out V { vec4 a; flat int i; } v; " + ov + "v.a = vec4(0); v.i = 1; }", true), {V, n + "out V { vec4 a; } v; " + ov + "}", 320, false, __LINE__},
        E32(F, e + p + "in V { vec4 a; flat int i; } v; out vec4 c; void main() { c = v.a * float(v.i); }", true), E32(F, e + p + "in V { int i; }; out vec4 c; void main() { c = vec4(i); }", false),
        E32(F, e + p + "in V { smooth uint u; }; out vec4 c; void main() { c = vec4(u); }", false),
        // Types and functions of GL_OES_gpu_shader5, _texture_buffer, _texture_cube_map_array, _texture_storage_multisample_2d_array, _sample_variables,
        // _shader_multisample_interpolation and _shader_image_atomic
        E32(F, e + p + "uniform highp samplerBuffer s; uniform highp isamplerCubeArray a; uniform highp samplerCubeArrayShadow h; uniform highp usampler2DMSArray m; out vec4 c; "
                       "void main() { c = texelFetch(s, 0) + vec4(texture(a, vec4(0))) + vec4(texture(h, vec4(0), 0.5)) + vec4(texelFetch(m, ivec3(0), 0)) + vec4(textureSize(s)); }", true),
        {F, n + p + "uniform highp samplerBuffer s; out vec4 c; void main() { c = texelFetch(s, 0); }", 320, false, __LINE__},
        E32(F, e + p + "sample in vec4 v; out vec4 c; void main() { precise vec4 f = fma(v, v, v); c = f + interpolateAtSample(v, gl_SampleID) + interpolateAtOffset(v, gl_SamplePosition) "
                       "+ vec4(gl_SampleMaskIn[0], gl_PrimitiveID, gl_Layer, 0); gl_SampleMask[0] = 1; }", true),
        {F, n + p + "out vec4 c; void main() { c = vec4(fma(1.0, 2.0, 3.0)); }", 320, false, __LINE__}, E32(F, e + p + "out vec4 c; void main() { int a[gl_MaxSamples]; c = vec4(a.length()); }", true),
        E32(F, e + p + "uniform highp sampler2D s[4]; uniform int k; out vec4 c; void main() { c = texture(s[k], vec2(0)) + textureGatherOffsets(s[0], vec2(0), ivec2[4](ivec2(0), ivec2(1), ivec2(0), ivec2(1))); }", true),
        E32(F, e + p + "layout(r32i) uniform highp iimage2D i; layout(r32f) uniform highp image2D f; out vec4 c; void main() { c = vec4(imageAtomicAdd(i, ivec2(0), 1), imageAtomicExchange(f, ivec2(0), 1.0), 0, 0); }", true),
        {F, n + p + "layout(r32i) uniform highp iimage2D i; out vec4 c; void main() { c = vec4(imageAtomicAdd(i, ivec2(0), 1)); }", 320, false, __LINE__},
        E32(F, e + p + "layout(rgba8) readonly uniform highp imageBuffer b; layout(rgba8) readonly uniform highp imageCubeArray a; out vec4 c; void main() { c = imageLoad(b, 0) + imageLoad(a, ivec3(0)); }", true),
        E32(F, e + p + "uniform highp sampler2DMS s; out vec4 c; void main() { c = vec4(imageSamples(s)); }", false),
        // Still without implicit conversions and mixed signedness
        E32(F, e + o + "int i = 1; float f = i; }", false), E32(F, e + o + "int i = 1; uint u = 2u; c = vec4(i + u); }", false),
        // layout(blend_support_*) out
        E32(F, e + p + "layout(blend_support_multiply, blend_support_hsl_luminosity) out; layout(blend_support_all_equations) out; out vec4 c; void main() { c = vec4(0); }", true),
        E32(F, e + p + "layout(blend_support_multiply) out vec4 c; void main() { c = vec4(0); }", false), {F, n + p + "layout(blend_support_multiply) out; " + o.substr(p.size()) + "}", 320, false, __LINE__},
#undef E32
    };
    for (const auto& c : t) {
        Shader sh;
        CHECK(compile(c.st, c.src.data(), c.src.size(), es32_options(c.es), sh) == c.ok, "line %d should %s: %s\n%s", c.line, c.ok ? "compile" : "fail", L(sh.log), c.src.substr(0, 600).c_str());
    }
    {
        Shader sh;
        const std::string s = e + p + "layout(blend_support_screen) out; layout(blend_support_darken) out; out vec4 c; void main() { c = vec4(0); }";
        CHECK(compile(F, s.data(), s.size(), es32_options(320), sh) && sh.blend_support == (2u | 8u), "blend_support mask 0x%x", sh.blend_support);
    }
    // Whole pipelines
    const std::string sv = e + "in vec4 p; out vec4 a; void main() { a = p; gl_Position = p; }";
    const std::string sc = e + tc + "in vec4 a[]; out vec4 b[]; void main() { b[gl_InvocationID] = a[gl_InvocationID]; gl_out[gl_InvocationID].gl_Position = gl_in[gl_InvocationID].gl_Position; "
                                    "gl_TessLevelOuter[0] = gl_TessLevelOuter[1] = gl_TessLevelOuter[2] = 2.0; gl_TessLevelInner[0] = 2.0; gl_BoundingBox[0] = vec4(-1); gl_BoundingBox[1] = vec4(1); }";
    // gl_BoundingBox is a patch output: what one invocation writes, another reads
    const std::string sc3 = e + tc + "out vec4 b[]; void main() { if (gl_InvocationID == 0) { gl_BoundingBox[0] = vec4(-1); gl_BoundingBox[1] = vec4(2); } barrier(); "
                                     "b[gl_InvocationID] = gl_BoundingBox[1]; gl_TessLevelOuter[0] = 1.0; }";
    const std::string sc2 = e + tc + "patch out vec4 unused; out vec4 b[]; void main() { unused = vec4(1); b[gl_InvocationID] = vec4(0); gl_TessLevelOuter[0] = 1.0; }";
    const std::string se = e + te + "in vec4 b[]; out vec4 d; void main() { d = b[0] * gl_TessCoord.x + b[1] * gl_TessCoord.y + b[2] * gl_TessCoord.z; gl_Position = gl_in[0].gl_Position; }";
    const std::string sg = e + gs + "in vec4 d[]; out G { vec4 g; } o; void main() { for (int i = 0; i < 3; i++) { o.g = d[i]; gl_Position = gl_in[i].gl_Position; EmitVertex(); } }";
    const std::string sf = e + p + "in G { vec4 g; } i; out vec4 c; void main() { c = i.g; }", sf2 = e + p + "in vec4 d; out vec4 c; void main() { c = d; }";
    const struct { const std::string *v, *c, *te, *g, *f; bool ok; int line; } l[] = {
        {&sv, &sc, &se, &sg, &sf, true, __LINE__}, {&sv, &sc, &se, nullptr, &sf2, true, __LINE__}, {&sv, &sc, &se, nullptr, &sf, false, __LINE__}, {&sv, &sc2, &se, nullptr, &sf2, true, __LINE__}, {&sv, &sc3, &se, nullptr, &sf2, true, __LINE__},
    };
    for (const auto& c : l) {
        Shader v, cs, es, g, f;
        Program pr;
        const Options op = es32_options(320);
        bool ok = compile(V, c.v->data(), c.v->size(), op, v) && compile(F, c.f->data(), c.f->size(), op, f) && compile(TC, c.c->data(), c.c->size(), op, cs) &&
                  compile(TE, c.te->data(), c.te->size(), op, es) && (!c.g || compile(G, c.g->data(), c.g->size(), op, g));
        CHECK(ok, "line %d: %s%s%s%s%s", c.line, L(v.log), L(cs.log), L(es.log), L(g.log), L(f.log));
        if (!ok) continue;
        CHECK(link(v, f, nullptr, 0, pr, nullptr, 0, {}, c.g ? &g : nullptr, false, &cs, &es) == c.ok, "line %d should %s: %s", c.line, c.ok ? "link" : "fail", L(pr.log));
        for (uint32_t s = 0; c.ok && pr.ok && s < kLinkStages; ++s) {
            const char* err = nullptr;
            if (pr.has(s)) CHECK(validate(pr.stage(s), &err), "line %d stage %u: %s", c.line, s, err ? err : "");
        }
        if (c.c != &sc3 || !pr.ok) continue;
        // Invocation 0 writes gl_BoundingBox; after the barrier every invocation reads it back into b[]
        interp::Program* ip = interp::create(pr.tc);
        CHECK(ip, "line %d: control shader for the interpreter", c.line);
        if (!ip) continue;
        const interp::Info& ci = interp::info(ip);
        uint32_t ob = ~0u, id[3] = {0, 1, 2};
        for (uint32_t i = 0; i < ci.outputs; ++i)
            if (interp::output(ip, i).sem == Sem::kGeneric) ob = i;
        std::vector<uint32_t> words(interp::patch_words(ci), 0);
        interp::Machine m;
        m.bind(ip);
        m.set_patch(words.data(), id, 3);
        for (uint32_t i = 0; i < ci.inputs; ++i)
            if (interp::input(ip, i).sem == Sem::kInvocationId)
                for (uint32_t l = 0; l < 3; ++l) m.in(i)->v[0][l] = id[l];
        m.start(0x7, false, ci.barrier);
        for (uint32_t k = 0; k < 8 && !m.resume(); ++k) {}
        CHECK(ob != ~0u && ci.patch_vertices == 3, "line %d: output b", c.line);
        for (uint32_t v = 0; ob != ~0u && v < 3; ++v)
            for (uint32_t k = 0; k < 4; ++k)
                CHECK(bf(words[interp::patch_word(ci, v, ob, k)]) == 2.0f, "line %d: invocation %u reads gl_BoundingBox[1].%u as %g", c.line, v, k,
                      bf(words[interp::patch_word(ci, v, ob, k)]));
        interp::destroy(ip);
    }
}
