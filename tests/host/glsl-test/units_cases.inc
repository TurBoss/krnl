// Multi-unit programs for glsl_test.cc: several shaders per stage, cross-unit and cross-stage link rules
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

struct UnitCase {
    const char* name;
    std::vector<const char*> vs, fs; // empty: kDefVs / kDefFs
    bool ok;                         // compiles and links
    const char* expect;              // substring of the compile or link log on failure
};

static bool compile_list(Stage st, const std::vector<const char*>& src, Shader& sh) {
    std::vector<size_t> len;
    for (const char* s : src) len.push_back(strlen(s));
    return compile_units(st, src.data(), len.data(), static_cast<uint32_t>(src.size()), Options{}, sh);
}

static void run_units() {
    const UnitCase cases[] = {
        {"centroid_mismatch", {"#version 120\ncentroid varying float v;\nvoid main() { gl_Position = gl_Vertex; v = 1.0; }\n",
                               "#version 120\nvarying float v;\nvoid f() { }\n"}, {}, false, "mismatched centroid"},
        {"invariant_mismatch", {"#version 120\ninvariant varying float v;\nvoid main() { gl_Position = gl_Vertex; v = 1.0; }\n",
                                "#version 120\nvarying float v;\nvoid f() { }\n"}, {}, false, "mismatched invariant"},
        {"equal_initializers", {"float g = 2.0;\nvoid f() { }\n", "float g = 2.0;\nvoid main() { gl_Position = gl_Vertex * g; }\n"}, {},
         true, nullptr},
        {"different_initializers", {"float g = 2.0;\nvoid f() { }\n", "float g = 3.0;\nvoid main() { gl_Position = gl_Vertex; }\n"}, {},
         false, "initialized differently"},
        {"nonconst_initializers", {"float g = gl_Vertex.x;\nvoid f() { }\n", "float g = gl_Vertex.x;\nvoid main() { gl_Position = gl_Vertex; }\n"},
         {}, false, "initialized differently or non-constantly"},
        {"unused_uniform_type_mismatch", {"uniform vec4 a;\nvoid main() { gl_Position = vec4(0.0); }\n"},
         {"uniform vec3 a;\nvoid main() { }\n"}, false, "declared with different types"},
        {"unused_varying_type_mismatch", {"varying vec4 a;\nvoid main() { gl_Position = vec4(0.0); }\n"},
         {"varying vec3 a;\nvoid main() { gl_FragColor = vec4(0.0); }\n"}, false, "has different types"},
        {"position_not_written", {"void main() { gl_FrontColor = vec4(0.3); }\n"}, {}, false, "does not write gl_Position"},
        {"position_written_in_function", {"void f() { gl_Position = gl_Vertex; }\n", "void f();\nvoid main() { f(); }\n"}, {},
         true, nullptr},
        {"varying_read_not_written", {"varying vec4 foo;\nvoid main() { gl_Position = ftransform(); }\n"},
         {"varying vec4 foo;\nvoid main() { gl_FragColor = foo; }\n"}, false, "not written by the vertex shader"},
        {"varying_written_by_out_param", {"varying vec4 foo[2];\nvoid set(out vec4 o) { o = vec4(1.0); }\n"
                                          "void main() { gl_Position = ftransform(); set(foo[1]); }\n"},
         {"varying vec4 foo[2];\nvoid main() { gl_FragColor = foo[1]; }\n"}, true, nullptr},
        {"stage_uniform_limits", {"uniform vec4 a[1000];\nuniform int i;\nvoid main() { gl_Position = a[i]; }\n"},
         {"uniform vec4 b[1000];\nuniform int j;\nvoid main() { gl_FragColor = b[j]; }\n"}, true, nullptr},
        {"stage_uniform_one_stage", {}, {"uniform vec4 b[3000];\nuniform int j;\nvoid main() { gl_FragColor = b[j]; }\n"},
         true, nullptr},
        {"uniform_stages_own_buffers", {"uniform vec4 a[3000];\nuniform int i;\nvoid main() { gl_Position = a[i]; }\n"},
         {"uniform vec4 b[1200];\nuniform int j;\nvoid main() { gl_FragColor = b[j]; }\n"}, true, nullptr},
        {"uniform_buffer_exceeded", {"uniform vec4 a[4096];\nuniform int i;\nvoid main() { gl_Position = a[i]; }\n"},
         {"void main() { gl_FragColor = vec4(1.0); }\n"}, false, "too many uniforms"},
        {"varying_declared_not_read", {"varying vec4 foo;\nvoid main() { gl_Position = ftransform(); }\n"},
         {"varying vec4 foo;\nvoid main() { gl_FragColor = vec4(1.0); }\n"}, true, nullptr},
        {"prototype_implicit_params", {"#version 120\nvec4 pos(vec4 a) { return a * 0.5; }\n",
                                       "#version 120\nvec4 pos(ivec4 a);\nvoid main() { gl_Position = pos(ivec4(1)); }\n"}, {}, true, nullptr},
        {"prototype_implicit_params_110", {"vec4 pos(vec4 a) { return a * 0.5; }\n",
                                           "vec4 pos(ivec4 a);\nvoid main() { gl_Position = pos(ivec4(1)); }\n"}, {}, false,
         "declared but not defined"},
    };
    for (const UnitCase& c : cases) {
        Shader vs, fs;
        Program p;
        const bool cv = compile_list(Stage::kVertex, c.vs.empty() ? std::vector<const char*>{kDefVs} : c.vs, vs);
        const bool cf = compile_list(Stage::kFragment, c.fs.empty() ? std::vector<const char*>{kDefFs} : c.fs, fs);
        const bool ok = cv && cf && link(vs, fs, nullptr, 0, p);
        const std::string log = std::string(L(vs.log)) + L(fs.log) + (cv && cf ? L(p.log) : "");
        CHECK(ok == c.ok, "units %s: %s unexpectedly:\n%s", c.name, ok ? "linked" : "failed", log.c_str());
        CHECK(!c.expect || log.find(c.expect) != std::string::npos, "units %s: expected '%s' in log:\n%s", c.name, c.expect,
              log.c_str());
    }
    {
        // A fixed-function stand-in vertex stage leaves user varyings undefined instead of failing the link
        Shader vs, fs;
        Program p;
        CHECK(compile_list(Stage::kVertex, {kDefVs}, vs) && compile_list(Stage::kFragment, {"varying vec4 c;\nvoid main() { gl_FragColor = c; }\n"}, fs),
              "units ff_varying: compile failed");
        CHECK(!link(vs, fs, nullptr, 0, p), "units ff_varying: user VS without the varying must not link");
        vs.flags |= kShFixedFunction;
        const bool ok = link(vs, fs, nullptr, 0, p);
        CHECK(ok && exec_program(p), "units ff_varying: stand-in VS link failed:\n%s", L(p.log));
    }
}
