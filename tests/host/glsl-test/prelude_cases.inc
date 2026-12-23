// Cached built-in declarations: every key input counts, user code never changes the cached copy, the count stays bounded
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include <atomic>
#include <thread>

static bool prelude_compile(Stage st, const std::string& src, const Options& o, Shader& sh) { return compile(st, src.data(), src.size(), o, sh); }

static void run_prelude() {
    const Stage V = Stage::kVertex, F = Stage::kFragment;
    Options o;
    o.max_version = 460, o.max_cull_distances = 8, o.draw_parameters = true;
    // An Options field that only a built-in constant shows: a second key, not the copy of the first
    const std::string lights = "#version 130\nfloat a[gl_MaxLights == 8 ? 1 : -1];\nvoid main() { gl_Position = vec4(a[0]); }\n";
    for (int k = 0; k < 2; ++k) {
        Shader a, b;
        Options o9 = o;
        o9.max_lights = 9;
        CHECK(prelude_compile(V, lights, o, a), "gl_MaxLights 8, round %d: %s", k, L(a.log));
        CHECK(!prelude_compile(V, lights, o9, b), "gl_MaxLights 9 from a cached 8, round %d", k);
    }
    // #extension in the middle of the source enables what follows; the next shader without it does not have it
    const std::string dp = "#version 140\nvoid f() {}\n#extension GL_ARB_shader_draw_parameters : enable\nvoid main() { gl_Position = vec4(gl_DrawIDARB); }\n";
    const std::string nodp = "#version 140\nvoid main() { gl_Position = vec4(gl_DrawIDARB); }\n";
    const std::string warn = "#version 140\n#extension GL_ARB_shader_draw_parameters : warn\nvoid main() { gl_Position = vec4(gl_DrawIDARB); }\n";
    const std::string off = "#version 140\n#extension GL_ARB_shader_draw_parameters : enable\n#extension GL_ARB_shader_draw_parameters : disable\n"
                            "void main() { gl_Position = vec4(gl_DrawIDARB); }\n";
    for (int k = 0; k < 2; ++k) {
        Shader a, b, c, d;
        CHECK(prelude_compile(V, dp, o, a), "#extension after a function, round %d: %s", k, L(a.log));
        CHECK(!prelude_compile(V, nodp, o, b), "gl_DrawIDARB without the extension, round %d", k);
        CHECK(prelude_compile(V, warn, o, c), "#extension : warn, round %d: %s", k, L(c.log));
        CHECK(!prelude_compile(V, off, o, d), "#extension : disable, round %d", k);
    }
    // GL_EXT_gpu_shader4 changes the declarations themselves (gl_VertexID in GLSL 1.20)
    for (int k = 0; k < 2; ++k) {
        Shader a, b;
        CHECK(prelude_compile(V, "#version 120\nvoid f() {}\n#extension GL_EXT_gpu_shader4 : enable\nvoid main() { gl_Position = vec4(gl_VertexID); }\n", o, a),
              "gl_VertexID of GL_EXT_gpu_shader4, round %d: %s", k, L(a.log));
        CHECK(!prelude_compile(V, "#version 120\nvoid main() { gl_Position = vec4(gl_VertexID); }\n", o, b), "gl_VertexID without the extension, round %d", k);
    }
    // Keywords and predefined macros follow the key; user macros stay in their compile
    for (int k = 0; k < 2; ++k) {
        Shader a, b, c, d, e, f, g, h;
        CHECK(prelude_compile(F, "#version 120\nfloat flat;\nvoid main() { gl_FragColor = vec4(flat); }\n", o, a), "flat in 1.20, round %d: %s", k, L(a.log));
        CHECK(!prelude_compile(F, "#version 130\nfloat flat;\nvoid main() { gl_FragColor = vec4(flat); }\n", o, b), "flat is a keyword in 1.30, round %d", k);
        CHECK(prelude_compile(F, "#version 150\n#if !defined(GL_core_profile) || defined(GL_compatibility_profile) || __VERSION__ != 150\n#error\n#endif\n"
                                 "out vec4 c;\nvoid main() { c = vec4(1.0); }\n", o, c), "core profile macros, round %d: %s", k, L(c.log));
        CHECK(prelude_compile(F, "#version 150 compatibility\n#if defined(GL_core_profile) || !defined(GL_compatibility_profile)\n#error\n#endif\n"
                                 "void main() { gl_FragColor = vec4(1.0); }\n", o, d), "compatibility profile macros, round %d: %s", k, L(d.log));
        CHECK(prelude_compile(F, "#version 130\n#define vec4 ivec4\nout ivec4 c;\nvoid main() { c = vec4(1); }\n", o, e), "#define vec4, round %d: %s", k, L(e.log));
        CHECK(prelude_compile(F, "#version 130\nout vec4 c;\nvoid main() { c = vec4(0.5); }\n", o, f), "vec4 after a #define elsewhere, round %d: %s", k, L(f.log));
        CHECK(!prelude_compile(F, "#version 130\n#undef GL_ARB_draw_buffers\nvoid main() { gl_FragColor = vec4(1.0); }\n", o, g), "#undef of a predefined macro");
        CHECK(prelude_compile(F, "#version 130\n#ifndef GL_ARB_draw_buffers\n#error\n#endif\nvoid main() { gl_FragColor = vec4(1.0); }\n", o, h),
              "GL_ARB_draw_buffers after an #undef elsewhere, round %d: %s", k, L(h.log));
        // #version 150 sets the profile; GL_ARB_compatibility still follows the context
        Options oc = o, ox = o;
        oc.compat = true, ox.compat = false;
        const std::string arbc = "#version 150\n#ifndef GL_ARB_compatibility\n#error\n#endif\nout vec4 c;\nvoid main() { c = vec4(1.0); }\n";
        Shader i, j;
        CHECK(prelude_compile(F, arbc, oc, i), "GL_ARB_compatibility of a compatibility context, round %d: %s", k, L(i.log));
        CHECK(!prelude_compile(F, arbc, ox, j), "GL_ARB_compatibility of a core context, round %d", k);
        // Units of different versions: the tokens of the first keep their names when the second brings other tables
        const char* units[] = {"#version 140\nin vec4 p;\nvoid f(float b);\nvoid main() { gl_Position = p; f(0.5); }\n",
                               "#version 150\nvoid f(float b) { gl_Position = vec4(b); }\n"};
        const size_t lens[] = {strlen(units[0]), strlen(units[1])};
        Shader u;
        CHECK(compile_units(V, units, lens, 2, o, u), "units of 1.40 and 1.50, round %d: %s", k, L(u.log));
    }
    // Redeclared built-ins change the shader's copy only
    auto prelude_sym = [](const Shader& sh, const char* name) -> const detail::Symbol* {
        for (uint32_t i = 0; i < sh.prelude_syms; ++i)
            if (!strcmp(sh.names.str(sh.syms[i].name), name)) return &sh.syms[i];
        return nullptr;
    };
    const std::string plain_vs = "#version 130\nvoid main() { gl_Position = vec4(0.0); gl_ClipDistance[7] = 1.0; }\n";
    for (int k = 0; k < 2; ++k) {
        Shader inv, clip, plain, coord, fs;
        CHECK(prelude_compile(V, "#version 130\ninvariant gl_Position;\nvoid main() { gl_Position = vec4(0.0); }\n", o, inv), "invariant gl_Position: %s", L(inv.log));
        const detail::Symbol* p = prelude_sym(inv, "gl_Position");
        CHECK(p && (p->flags & detail::kSymInvariant), "invariant on the shader's gl_Position, round %d", k);
        CHECK(prelude_compile(V, "#version 130\nout float gl_ClipDistance[4];\nvoid main() { gl_Position = vec4(0.0); gl_ClipDistance[3] = 1.0; }\n", o, clip),
              "gl_ClipDistance[4]: %s", L(clip.log));
        CHECK(prelude_compile(V, plain_vs, o, plain), "gl_ClipDistance[7] after a redeclaration elsewhere, round %d: %s", k, L(plain.log));
        p = prelude_sym(plain, "gl_Position");
        CHECK(p && !(p->flags & detail::kSymInvariant), "gl_Position of the next shader is not invariant, round %d", k);
        CHECK(prelude_compile(F, "#version 150\nlayout(origin_upper_left) in vec4 gl_FragCoord;\nout vec4 c;\nvoid main() { c = gl_FragCoord; }\n", o, coord) &&
                  (coord.flags & kShUpperLeft), "gl_FragCoord upper left: %s", L(coord.log));
        CHECK(prelude_compile(F, "#version 150\nout vec4 c;\nvoid main() { c = gl_FragCoord; }\n", o, fs) && !(fs.flags & kShUpperLeft),
              "gl_FragCoord of the next shader, round %d: %s", k, L(fs.log));
    }
    // User macros stay out of the declarations: gl_PointParameters has a member 'size'
    {
        Shader a, b;
        CHECK(prelude_compile(V, "#version 120\n#define size 1\nvoid main() { gl_Position = vec4(gl_Point.fadeThresholdSize); }\n", o, a), "#define size: %s", L(a.log));
        CHECK(prelude_compile(V, "#version 120\nvoid main() { gl_Position = vec4(gl_Point.size); }\n", o, b), "gl_Point.size: %s", L(b.log));
    }
    // More keys than the cache holds: the count stays bounded and every key still gives its own constants
    for (uint32_t n = 1; n <= 48; ++n) {
        Options on = o;
        on.max_lights = n;
        Shader a;
        const std::string src = "#version 130\nfloat a[gl_MaxLights == " + std::to_string(n) + " ? 1 : -1];\nvoid main() { gl_Position = vec4(a[0]); }\n";
        CHECK(prelude_compile(V, src, on, a), "gl_MaxLights %u: %s", n, L(a.log));
    }
    const PreludeStats st = prelude_stats();
    CHECK(st.count > 0 && st.count <= 32 && st.bytes > 0, "%u keys held, %zu bytes", st.count, st.bytes);
    CHECK(st.pp_count > 0 && st.pp_count <= 32 && st.pp_bytes > 0, "%u preprocessor keys held, %zu bytes", st.pp_count, st.pp_bytes);
    Shader again;
    CHECK(prelude_compile(V, lights, o, again), "the first key after eviction: %s", L(again.log));
    // Threads compiling at once, with more keys than the cache holds, each get the constants of their own key
    std::atomic<int> wrong{0};
    std::vector<std::thread> th;
    for (uint32_t w = 0; w < 8; ++w)
        th.emplace_back([&, w] {
            for (uint32_t i = 0; i < 60; ++i) {
                Options on = o;
                on.max_lights = 1 + (w * 7 + i) % 40;
                const std::string src = "#version 130\nfloat a[gl_MaxLights == " + std::to_string(on.max_lights) + " ? 1 : -1];\nvoid main() { gl_Position = vec4(a[0]); }\n";
                Shader a;
                if (!prelude_compile(V, src, on, a)) ++wrong;
            }
        });
    for (std::thread& x : th) x.join();
    CHECK(wrong == 0, "%d of 480 compiles in 8 threads got another key's declarations", wrong.load());
}
