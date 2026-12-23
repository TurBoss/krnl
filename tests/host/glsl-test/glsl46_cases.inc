// GLSL 4.40 to 4.60 and the extensions they took over: what compiles, results of the built-ins
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

static Options g46_options(bool on, bool vote) {
    Options o;
    o.max_version = on ? 460 : 430, o.derivative_control = on, o.texture_ms = on, o.group_vote = vote, o.gpu_shader5 = o.separate = o.cube_array = true;
    o.draw_parameters = true, o.max_cull_distances = 8, o.max_varying_vec4s = 32;
    o.images = o.atomic_counters = true, o.max_combined_images = o.max_image_units = o.max_shader_outputs = 16;
    o.max_combined_counter_buffers = o.max_counter_bindings = 4, o.max_combined_counters = 32, o.max_counter_buffer_size = 64;
    for (uint32_t s = 0; s < kStages; ++s) o.max_images[s] = 8, o.max_counter_buffers[s] = 1, o.max_counters[s] = 16;
    return o;
}

static void run_glsl46() {
    const std::string dc = "#extension GL_ARB_derivative_control : require\n", ts = "#extension GL_ARB_shader_texture_image_samples : require\n",
                      gv = "#extension GL_ARB_shader_group_vote : require\n", dp = "#extension GL_ARB_shader_draw_parameters : require\n";
    const Stage V = Stage::kVertex, F = Stage::kFragment;
    const std::string v[] = {"#version 150\n", "#version 430\n", "#version 440\n", "#version 450\n", "#version 460\n"};
    const std::string der = "in vec3 a; out vec4 c; void main() { c = vec4(dFdxFine(a) + dFdyCoarse(a) + fwidthFine(a) + dFdxCoarse(a) + fwidthCoarse(a), dFdyFine(a.x)); }";
    const std::string smp = "uniform sampler2DMS s; uniform isampler2DMSArray t; out vec4 c; void main() { c = vec4(textureSamples(s), textureSamples(t), 0, 1); }";
    const std::string vot = "in float a; out vec4 c; void main() { c = vec4(anyInvocationARB(a > 0.0), allInvocationsARB(a > 0.0), allInvocationsEqualARB(a > 0.0), 1); }";
    const std::string core = "in float a; out vec4 c; void main() { c = vec4(anyInvocation(a > 0.0), allInvocations(a > 0.0), allInvocationsEqual(a > 0.0), 1); }";
    const std::string draw = "void main() { gl_Position = vec4(gl_BaseVertex, gl_BaseInstance, gl_DrawID, 1); }";
    const std::string drawa = "void main() { gl_Position = vec4(gl_BaseVertexARB, gl_BaseInstanceARB, gl_DrawIDARB, 1); }";
    const struct { Stage st; std::string src; bool ok, on; int line; } t[] = {
#define C46(st, src, ok) {st, src, ok, true, __LINE__}
        C46(F, v[0] + dc + der, true), C46(F, v[0] + der, false), C46(F, v[2] + der, false), C46(F, v[3] + der, true), C46(F, v[4] + der, true),
        C46(V, v[3] + "in vec4 p; void main() { gl_Position = dFdxFine(p); }", false),
        C46(F, v[3] + "flat in int a; out vec4 c; void main() { c = vec4(dFdxFine(a)); }", true), // converts to float
        C46(F, v[0] + ts + smp, true), C46(F, v[0] + smp, false), C46(F, v[2] + smp, false), C46(F, v[3] + smp, true), C46(V, v[3] + "uniform sampler2DMS s; void main() { gl_Position = vec4(textureSamples(s)); }", true),
        C46(F, v[3] + "uniform sampler2D s; out vec4 c; void main() { c = vec4(textureSamples(s)); }", false),
        C46(F, v[3] + "layout(rgba8) readonly uniform image2DMS i; writeonly uniform image2DMSArray j; out vec4 c; void main() { c = vec4(imageSamples(i), imageSamples(j), 0, 0); }", true),
        C46(F, v[1] + "layout(rgba8) uniform image2DMS i; out vec4 c; void main() { c = vec4(imageSamples(i)); }", false),
        C46(F, v[3] + "layout(rgba8) uniform image2D i; out vec4 c; void main() { c = vec4(imageSamples(i)); }", false),
        C46(F, v[0] + gv + vot, true), C46(F, v[0] + vot, false), C46(F, v[3] + vot, false), C46(F, v[4] + gv + vot, true), C46(F, v[4] + vot, false),
        C46(F, v[3] + gv + core, false), C46(F, v[4] + core, true), C46(F, v[4] + "in float a; out vec4 c; void main() { c = vec4(anyInvocation(a)); }", false),
        C46(V, v[4] + draw, true), C46(V, v[3] + draw, false), C46(V, v[3] + dp + draw, false), C46(V, v[4] + dp + drawa, true), C46(V, v[4] + drawa, false),
        C46(V, v[3] + "const int gl_BaseVertexes = 1; void main() { gl_Position = vec4(0); }", false), // reserved prefix
        C46(V, v[4] + "int gl_DrawID2() { return 1; } void main() { gl_Position = vec4(0); }", false),
        C46(V, v[3] + "#if __VERSION__ != 450 || GL_core_profile != 1\n#error\n#endif\nvoid main() { gl_Position = vec4(0); }", true),
        C46(V, "#version 460 compatibility\nvoid main() { gl_Position = ftransform(); }", true), C46(V, "#version 470\nvoid main() { gl_Position = vec4(0); }", false),
        C46(V, v[3] + "out float gl_CullDistance[2]; void main() { gl_Position = vec4(0); gl_CullDistance[1] = 1.0; }", true),
        C46(V, v[2] + "out float gl_CullDistance[2]; void main() { gl_Position = vec4(0); gl_CullDistance[1] = 1.0; }", false),
        C46(V, v[2] + "out block { layout(location = 2, component = 1) vec2 a; }; void main() { gl_Position = vec4(a, 0, 0); a = vec2(0); }", true),
        C46(V, v[1] + "layout(location = 2, component = 1) out vec2 a; void main() { gl_Position = vec4(0); a = vec2(0); }", false),
        C46(F, v[4] + "layout(binding = 0) uniform atomic_uint n; out vec4 c; void main() { c = vec4(atomicCounterAdd(n, 2u) + atomicCounterSubtract(n, 1u) + atomicCounterMin(n, 1u) + atomicCounterMax(n, 1u)\n"
                       "+ atomicCounterAnd(n, 1u) + atomicCounterOr(n, 1u) + atomicCounterXor(n, 1u) + atomicCounterExchange(n, 1u) + atomicCounterCompSwap(n, 1u, 2u)); }", true),
        C46(F, v[3] + "layout(binding = 0) uniform atomic_uint n; out vec4 c; void main() { c = vec4(atomicCounterAdd(n, 2u)); }", false),
#undef C46
        // Not offered
        {F, v[0] + dc + der, false, false, __LINE__}, {F, v[0] + ts + smp, false, false, __LINE__}, {V, v[2] + "void main() { gl_Position = vec4(0); }", false, false, __LINE__},
    };
    for (const auto& c : t) {
        Shader sh;
        CHECK(compile(c.st, c.src.data(), c.src.size(), g46_options(c.on, true), sh) == c.ok, "line %d should %s: %s", c.line, c.ok ? "compile" : "fail", L(sh.log));
    }
    // Results with one invocation, with and without the operation
    for (const bool vote : {false, true}) {
        const struct { const char* expr; } x[] = {{"anyInvocation(z == 0)"}, {"!anyInvocation(z != 0)"}, {"allInvocations(z == 0)"}, {"!allInvocations(z != 0)"}, {"allInvocationsEqual(z == 0)"},
            {"allInvocationsEqual(z != 0)"}, {"anyInvocation(true) && !anyInvocation(false)"}, {"dFdxFine(float(z)) == 0.0 && fwidthCoarse(float(z)) == 0.0"}};
        for (const auto& e : x) {
            Run r;
            const bool built = r.build("#version 150\nin vec4 pos; void main() { gl_Position = pos; }",
                                       std::string("#version 460\nuniform int z; out vec4 c; void main() { c = vec4(") + e.expr + " ? 1.0 : 0.0); }", g46_options(true, vote));
            CHECK(built, "%s", e.expr);
            if (built) CHECK(r.exec() && r.color[0] == 1.0f, "vote %d: %s", vote, e.expr);
        }
        // Votes stay in their branch and only appear with the driver's operation
        Shader vs, fs;
        Program p;
        const std::string src = v[4] + "in float a; out vec4 c; void main() { bool b = false; if (a > 0.5) b = anyInvocation(a > 0.7); c = vec4(b); }";
        const std::string vsrc = v[4] + "in vec4 p; out float a; void main() { gl_Position = p; a = p.x; }";
        const Options o = g46_options(true, vote);
        CHECK(compile(V, vsrc.data(), vsrc.size(), o, vs) && compile(F, src.data(), src.size(), o, fs) && link(vs, fs, nullptr, 0, p), "%s%s%s", L(vs.log), L(fs.log), L(p.log));
        uint32_t ifs = 0, in = 0, all = 0, depth = 0;
        for (const Inst& i : p.fs.code) {
            ifs += i.op == Op::kIf, depth += i.op == Op::kIf, depth -= i.op == Op::kEndIf;
            all += i.op == Op::kVoteAny, in += i.op == Op::kVoteAny && depth;
        }
        CHECK(all == vote && in == all && (!vote || ifs == 1), "vote %d: %u votes, %u inside of %u branches", vote, all, in, ifs);
    }
    // The words textureSamples() and imageSamples() read
    {
        Shader vs, fs;
        Program p;
        const std::string src = v[3] + "uniform sampler2D x; uniform sampler2DMS s[5]; layout(rgba8) uniform image2DMS i; out vec4 c;\n"
                                       "void main() { c = texture(x, vec2(0)) + vec4(textureSamples(s[4]), textureSamples(s[0]), imageSamples(i), texelFetch(s[4], ivec2(0), 0).x); }";
        const Options o = g46_options(true, false);
        CHECK(compile(V, kG5v.data(), kG5v.size(), o, vs) && compile(F, src.data(), src.size(), o, fs) && link(vs, fs, nullptr, 0, p), "%s%s%s", L(vs.log), L(fs.log), L(p.log));
        CHECK(p.tex_samples[1] != kNoSlot && p.tex_samples[0] == kNoSlot && p.image_size[1] != kNoSlot, "slots %u %u %u", p.tex_samples[0], p.tex_samples[1], p.image_size[1]);
        CHECK(p.uniform_vec4s[1] >= p.tex_samples[1] + 2, "%u vec4s, samples at %u", p.uniform_vec4s[1], p.tex_samples[1]);
    }
    // Block sizes past GL_MAX_*_BLOCK_SIZE compile and fail to link, also where the bytes do not fit 32 bits
    {
        Options o = g46_options(true, false);
        o.storage_buffers = o.uniform_blocks = true, o.max_storage_block_size = 0x7ffffffcu, o.max_block_size = 65536;
        o.max_storage_blocks[1] = o.max_combined_storage_blocks = o.max_storage_bindings = 4;
        const struct { const char* decl; bool links; } b[] = {
            {"layout(std140) buffer S { vec4 v[134217727]; };", true}, {"layout(std140) buffer S { vec4 v[134217728]; };", false},
            {"layout(std430) buffer S { vec4 v[268435457]; };", false}, {"layout(std430) buffer S { float f; vec4 v[134217727]; vec4 w[134217727]; };", false},
            {"struct T { vec4 a[134217728]; }; layout(std430) buffer S { T t[3]; };", false}, {"layout(std140) uniform U { float v[1073741824]; };", false},
            {"layout(std140) uniform U { vec4 v[4096]; };", true}, {"layout(std140) uniform U { vec4 v[4097]; };", false},
        };
        for (const auto& c : b) {
            Shader vs, fs;
            Program p;
            const std::string src = v[3] + c.decl + " out vec4 c; void main() { c = vec4(1.0); }";
            const bool built = compile(V, kG5v.data(), kG5v.size(), o, vs) && compile(F, src.data(), src.size(), o, fs);
            CHECK(built, "%s: %s", c.decl, L(fs.log));
            if (built) CHECK(link(vs, fs, nullptr, 0, p) == c.links, "%s should %s: %s", c.decl, c.links ? "link" : "fail", L(p.log));
        }
    }
}
