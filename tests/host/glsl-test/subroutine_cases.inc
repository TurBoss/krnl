// GL_ARB_shader_subroutine: what compiles and links, the program's tables and the selected functions
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

static const std::string kSr = "#version 150\n#extension GL_ARB_shader_subroutine : require\n";
static const std::string kSubLoc = kSr + "#extension GL_ARB_explicit_uniform_location : require\n";
static const std::string kSubT = "subroutine float T(float x);\nsubroutine(T) float a(float x) { return x + 1.0; }\nsubroutine(T) float b(float x) { return x * 4.0; }\n";
static const std::string kSubMain = "out vec4 c; void main() { c = vec4(u(2.0)); }";

// 0: does not compile, 1: does not link, 2: links
static int sub_link(const std::vector<std::string>& vs, const std::vector<std::string>& fs, Program& p, std::string& log) {
    Shader sh[2];
    bool ok = true;
    for (uint32_t s = 0; s < 2; ++s) {
        std::vector<const char*> src;
        std::vector<size_t> len;
        for (const std::string& x : s ? fs : vs) src.push_back(x.data()), len.push_back(x.size());
        Options o;
        o.max_version = 400, o.separate = true;
        ok &= compile_units(s ? Stage::kFragment : Stage::kVertex, src.data(), len.data(), static_cast<uint32_t>(src.size()), o, sh[s]);
        log += L(sh[s].log);
    }
    if (!ok) return 0;
    ok = link(sh[0], sh[1], nullptr, 0, p);
    log += L(p.log);
    return ok ? 2 : 1;
}

static void sub_case(int want, const std::vector<std::string>& vs, const std::vector<std::string>& fs, const char* expect, int line) {
    Program p;
    std::string log;
    const int got = sub_link(vs, fs, p, log);
    CHECK(got == want && log.find("internal") == std::string::npos && (!expect || log.find(expect) != std::string::npos), "line %d: got %d: %s", line, got, log.c_str());
    if (verbose && got < 2) printf("  %s", log.c_str());
}
#define SUB_F(want, src, expect) sub_case(want, {kG5v}, {src}, expect, __LINE__)

// Runs a fragment shader that writes vec4(result) with indices for its subroutine uniforms, by name
static void sub_run(const std::string& src, const std::vector<std::pair<const char*, uint32_t>>& sel, float want, int line) {
    Options o;
    o.max_version = 400;
    Run r;
    const bool built = r.build("#version 150\nin vec4 pos; void main() { gl_Position = pos; }", src, o);
    CHECK(built, "line %d", line);
    if (!built) return;
    for (const auto& s : sel) {
        uint32_t u = 0, e = 0;
        const bool found = find_sub_uniform(r.p, 1, s.first, strlen(s.first), u, e);
        CHECK(found, "line %d: no subroutine uniform %s", line, s.first);
        if (found) r.cbuf[1][r.p.uniforms[r.p.sub_uniforms[u].uniform].offset[1] + e * 4] = s.second;
    }
    CHECK(r.exec() && r.color[0] == want, "line %d: %g, not %g", line, r.color[0], want);
}

static void run_subroutines() {
    // Results: the default is the first compatible function, then every selection
    const std::string one = kSr + kSubT + "subroutine uniform T u;\n" + kSubMain;
    sub_run(one, {}, 3.0f, __LINE__);
    sub_run(one, {{"u", 0}}, 3.0f, __LINE__);
    sub_run(one, {{"u", 1}}, 8.0f, __LINE__);
    sub_run("#version 400\n" + kSubT + "subroutine uniform T u;\n" + kSubMain, {{"u", 1}}, 8.0f, __LINE__);
    const std::string arr = kSr + kSubT + "subroutine uniform T u[3]; uniform int z;\nout vec4 c; void main() { float r = 0.0; for (int i = 0; i < u.length(); ++i) r = r * 10.0 + u[i + z](1.0); c = vec4(r); }";
    sub_run(arr, {}, 222.0f, __LINE__);
    sub_run(arr, {{"u[1]", 1}}, 242.0f, __LINE__);
    sub_run(arr, {{"u", 1}, {"u[2]", 1}}, 424.0f, __LINE__);
    const std::string aoa = "#version 430\n" + kSubT + "subroutine uniform T u[2][2];\nout vec4 c; void main() { c = vec4(u[0][0](1.0) + 10.0 * u[0][1](1.0) + 100.0 * u[1][0](1.0) + 1000.0 * u[1][1](1.0)); }";
    {
        Options o;
        o.max_version = 430;
        Run r;
        CHECK(r.build("#version 150\nin vec4 pos; void main() { gl_Position = pos; }", aoa, o), "arrays of arrays");
        uint32_t u = 0, e = 0;
        CHECK(r.p.sub_uniforms.size() == 2 && sub_locations(r.p, 1) == 4 && find_sub_uniform(r.p, 1, "u[1][0]", 7, u, e) && u == 1 && !e, "%zu uniforms", r.p.sub_uniforms.size());
        r.cbuf[1][r.p.uniforms[r.p.sub_uniforms[u].uniform].offset[1]] = 1;
        CHECK(r.exec() && r.color[0] == 2422.0f, "%g", r.color[0]);
    }
    // out and inout parameters, void and functions of two types
    const std::string out = kSr + "subroutine void S(in int k, out float a, inout vec2 b);\nsubroutine int N(int x);\n"
        "subroutine(S) void f(in int k, out float a, inout vec2 b) { a = float(k); b += 1.0; }\n"
        "subroutine(S) void g(in int k, out float a, inout vec2 b) { a = 0.5; b = b.yx * 2.0; }\n"
        "subroutine(N) int n(int x) { return x; }\nsubroutine uniform S s; subroutine uniform N q; uniform float z;\n"
        "out vec4 c; void main() { float a; vec2 b = vec2(z + 1.0, 3.0); s(q(7), a, b); c = vec4(a + b.x * 10.0 + b.y * 100.0); }";
    sub_run(out, {{"s", 0}}, 427.0f, __LINE__);
    sub_run(out, {{"s", 1}}, 260.5f, __LINE__);
    sub_run(kSr + "subroutine float T(float x); subroutine float V(float x);\nsubroutine(T, V) float a(float x) { return x; }\nsubroutine(V) float b(float x) { return -x; }\n"
            "subroutine uniform T t; subroutine uniform V v;\nout vec4 c; void main() { c = vec4(t(3.0) + v(1.0)); }", {{"v", 1}}, 2.0f, __LINE__);
    // Arguments convert, side effects of one call happen once, other functions may call subroutine uniforms
    sub_run(kSr + kSubT + "subroutine uniform T u;\nint n = 0; int next() { return ++n; } float via() { return u(next()); }\nout vec4 c; void main() { float r = via(); c = vec4(r + float(n) * 100.0); }", {{"u", 1}}, 104.0f, __LINE__);
    // Globals written by the selected function only
    sub_run(kSr + "float g = 0.0;\nsubroutine void T();\nsubroutine(T) void a() { g += 1.0; }\nsubroutine(T) void b() { g += 10.0; }\nsubroutine uniform T u[2];\nout vec4 c; void main() { u[0](); u[1](); c = vec4(g); }", {{"u[1]", 1}}, 11.0f, __LINE__);
    // Functions with subroutine types can be called by name, prototypes may come first
    sub_run(kSr + "float a(float x);\n" + kSubT + "subroutine uniform T u;\nout vec4 c; void main() { c = vec4(a(1.0) + u(1.0)); }", {{"u", 1}}, 6.0f, __LINE__);
    sub_run(kSr + "subroutine vec3[2] T(const in vec3 x[2]);\nsubroutine(T) vec3[2] a(const in vec3 x[2]) { return x; }\nsubroutine(T) vec3[2] b(const in vec3 x[2]) { return vec3[2](x[1], x[0]); }\nsubroutine uniform T u; uniform float z;\n"
            "out vec4 c; void main() { c = vec4(u(vec3[2](vec3(z + 1.0), vec3(z + 2.0)))[0].y); }", {{"u", 1}}, 2.0f, __LINE__);

    // Tables
    {
        Program p;
        std::string log;
        const std::string src = kSubLoc + "subroutine float T(float x); subroutine float V(float x);\n"
            "layout(index = 3) subroutine(T) float a(float x) { return x; }\nsubroutine(T, V) float b(float x) { return -x; }\nlayout(index = 1) subroutine(V) float d(float x) { return 0.0; }\n"
            "layout(location = 2) subroutine uniform T u; subroutine uniform V v[2]; subroutine uniform T w; subroutine uniform T unused;\n"
            "uniform float f; out vec4 c; void main() { c = vec4(u(f) + v[0](f) + v[1](f) + w(f)); }";
        CHECK(sub_link({kG5v}, {src}, p, log) == 2, "%s", log.c_str());
        CHECK(p.subroutines.size() == 3 && sub_indices(p, 1) == 4 && !sub_indices(p, 0) && p.sub_uniforms.size() == 3 && sub_locations(p, 1) == 4, "%zu subroutines, %u locations", p.subroutines.size(), sub_locations(p, 1));
        uint32_t u = 0, e = 0;
        CHECK(find_sub_uniform(p, 1, "u", 1, u, e) && p.sub_uniforms[u].location == 2 && p.sub_uniforms[u].ncompat == 2, "u");
        CHECK(find_sub_uniform(p, 1, "v[1]", 4, u, e) && e == 1 && p.sub_uniforms[u].location == 0 && p.sub_uniforms[u].is_array, "v");
        CHECK(p.sub_compat[p.sub_uniforms[u].compat] == 0 && p.sub_compat[p.sub_uniforms[u].compat + 1] == 1, "functions of v");
        CHECK(find_sub_uniform(p, 1, "w", 1, u, e) && p.sub_uniforms[u].location == 3, "w");
        CHECK(!find_sub_uniform(p, 1, "unused", 6, u, e) && !find_sub_uniform(p, 0, "u", 1, u, e) && !find_sub_uniform(p, 1, "v[2]", 4, u, e), "absent");
        CHECK(p.active_uniforms == 1 && !strcmp(p.str(p.uniforms[0].name), "f") && p.locations.size() == 1, "%u uniforms", p.active_uniforms);
        // Through a program binary
        gpu::Vec<uint8_t> bin;
        Program q;
        CHECK(save(p, 1, bin) && load(bin.data(), bin.size(), 1, Options{}, q) && q.sub_uniforms.size() == 3 && find_sub_uniform(q, 1, "w", 1, u, e) && q.sub_uniforms[u].location == 3 && q.subroutines.size() == 3, "binary");
    }
    // The same names in two stages are different subroutines and uniforms
    const std::string v2 = kSr + "subroutine vec4 T(vec4 x);\nsubroutine(T) vec4 a(vec4 x) { return x; }\nsubroutine uniform T u; in vec4 p; void main() { gl_Position = u(p); }";
    {
        Program p;
        std::string log;
        CHECK(sub_link({v2}, {one}, p, log) == 2 && p.sub_uniforms.size() == 2 && p.subroutines.size() == 3 && !p.active_uniforms, "%s", log.c_str());
    }
    // Several units of a stage
    const std::string decl = kSr + "subroutine float T(float x);\nsubroutine uniform T u;\n";
    sub_case(2, {kG5v}, {decl + kSubMain, kSr + kSubT}, nullptr, __LINE__);
    sub_case(0, {kG5v}, {decl + kSubMain, kSr + "subroutine float T(int x);\nsubroutine(T) float a(int x) { return 1.0; }"}, "different parameters", __LINE__);
    sub_case(0, {kG5v}, {decl + kSubMain, kSr + kSubT + "subroutine float V(float x); subroutine uniform V u; float f() { return u(1.0); }"}, nullptr, __LINE__);
    SUB_F(1, decl + kSubMain, "no compatible subroutine");
    SUB_F(2, decl + "out vec4 c; void main() { c = vec4(1.0); }", nullptr); // not active

    // Declarations
    const std::string m = "out vec4 c; void main() { c = vec4(1.0); }";
    SUB_F(0, "#version 150\n" + kSubT + m, nullptr);
    SUB_F(2, "#version 150\nint subroutine; " + m, nullptr);
    SUB_F(0, kSr + "int subroutine; " + m, nullptr);
    SUB_F(2, kSr + kSubT + "uniform subroutine T x;" + m, nullptr);
    SUB_F(0, kSr + "subroutine int x;" + m, nullptr);
    SUB_F(0, kSr + "subroutine() float a(float x) { return x; }" + m, nullptr);
    SUB_F(0, kSr + "subroutine(T) float a(float x) { return x; }" + m, "not a subroutine type");
    SUB_F(0, kSr + "subroutine float T(float x); subroutine(T,) float a(float x) { return x; }" + m, nullptr);
    SUB_F(0, kSr + "subroutine float T(float x); subroutine(int) float a(float x) { return x; }" + m, nullptr);
    SUB_F(0, kSr + "subroutine float T(float x); subroutine(T) float a(float x);" + m, "definition");
    SUB_F(0, kSr + "subroutine float T(float x) { return x; }" + m, nullptr);
    SUB_F(0, kSr + "subroutine float T(float x); subroutine(T) int a(float x) { return 1; }" + m, "does not match");
    SUB_F(0, kSr + "subroutine float T(float x); subroutine(T) float a(int x) { return 1.0; }" + m, "does not match");
    SUB_F(0, kSr + "subroutine float T(float x); subroutine(T) float a(inout float x) { return 1.0; }" + m, "does not match");
    SUB_F(0, kSr + "subroutine float T(float x); subroutine(T) float a() { return 1.0; }" + m, "does not match");
    SUB_F(0, kSr + "subroutine float T(float x); subroutine void V(float x); subroutine(T, V) float a(float x) { return 1.0; }" + m, "does not match");
    SUB_F(0, kSr + kSubT + "float a(int x) { return 1.0; }" + m, "overloaded");
    SUB_F(0, kSr + "subroutine float T(float x); float T(float x) { return x; }" + m, "redeclared");
    SUB_F(0, kSr + "float T(float x); subroutine float T(float x);" + m, "redeclared");
    SUB_F(0, kSr + kSubT + "float T;" + m, nullptr);
    SUB_F(0, kSr + kSubT + "subroutine subroutine uniform T u;" + m, "duplicate");
    SUB_F(0, kSr + kSubT + "subroutine uniform T u = a;" + m, nullptr);
    SUB_F(0, kSr + kSubT + "subroutine uniform float u;" + m, nullptr);
    SUB_F(0, kSr + kSubT + "uniform T u;" + m, nullptr);
    SUB_F(0, kSr + kSubT + "subroutine in T u;" + m, nullptr);
    SUB_F(0, kSr + kSubT + "subroutine T u;" + m, nullptr);
    SUB_F(0, kSr + kSubT + "out vec4 c; void main() { subroutine uniform T u; c = vec4(1.0); }", nullptr);
    // Uses
    const std::string u = kSr + kSubT + "subroutine uniform T u; subroutine uniform T w[2]; uniform uint k;\nout vec4 c; void main() { c = vec4(1.0); ";
    SUB_F(2, u + "c.x = u(1.0) + w[0](1) + w[k](2.0) + float(w.length()); }", nullptr);
    SUB_F(0, u + "c.x = T(1.0); }", "subroutine type");
    SUB_F(0, u + "uint x = u; }", "only be called");
    SUB_F(0, u + "u = 1u; }", "only be called");
    SUB_F(0, u + "uint x = w[0]; }", "only be called");
    SUB_F(0, u + "c.x = w(1.0); }", "only be called");
    SUB_F(0, u + "c.x = u(1.0, 2.0); }", "to 'T'");
    SUB_F(0, u + "c.x = u(vec2(1.0)); }", "to 'T'");
    SUB_F(0, u + "c.x = u(); }", "to 'T'");
    SUB_F(0, kSr + "subroutine float T(float x); subroutine uniform T u;\nsubroutine(T) float a(float x) { return u(x); }\nout vec4 c; void main() { c = vec4(u(1.0)); }", "recurs");
    // Layouts
    const std::string t = "subroutine float T(float x);\n", f = " subroutine(T) float a(float x) { return x; }\n";
    SUB_F(2, kSubLoc + t + "layout(index = 255)" + f + m, nullptr);
    SUB_F(2, kSubLoc + t + "subroutine(T) layout(index = 2) float a(float x) { return x; }\n" + m, nullptr);
    SUB_F(0, kSr + t + "layout(index = 1)" + f + m, nullptr);
    SUB_F(0, kSubLoc + t + "layout(index = 256)" + f + m, "GL_MAX_SUBROUTINES");
    SUB_F(0, kSubLoc + t + "layout(location = 1)" + f + m, "does not apply");
    SUB_F(0, kSubLoc + t + "layout(index = 1)" + f + "layout(index = 1) subroutine(T) float b(float x) { return x; }\n" + m, "more than one");
    SUB_F(0, kSubLoc + "layout(index = 1) " + t + m, nullptr);
    SUB_F(0, kSubLoc + t + f + "layout(index = 1) subroutine uniform T u;" + m, nullptr);
    SUB_F(0, kSubLoc + t + f + "layout(location = 1024) subroutine uniform T u;" + m, "GL_MAX_SUBROUTINE_UNIFORM_LOCATIONS");
    SUB_F(1, kSubLoc + t + f + "layout(location = 1) subroutine uniform T u[2]; layout(location = 2) subroutine uniform T w; out vec4 c; void main() { c = vec4(u[1](1.0) + w(1.0)); }", "overlapping");
    SUB_F(2, kSubLoc + t + f + "layout(location = 1) subroutine uniform T u; layout(location = 1) uniform float w; out vec4 c; void main() { c = vec4(u(w)); }", nullptr);
    SUB_F(1, kSubLoc + t + f + "layout(location = 1023) subroutine uniform T u[2]; out vec4 c; void main() { c = vec4(u[1](1.0)); }", "too many");
    // Limits: 256 functions, one more does not fit
    std::string many = kSr + t;
    for (int i = 0; i < 256; ++i) many += "subroutine(T) float f" + std::to_string(i) + "(float x) { return x + " + std::to_string(i) + ".0; }\n";
    sub_run(many + "subroutine uniform T u;\n" + kSubMain, {{"u", 200}}, 202.0f, __LINE__);
    SUB_F(0, many + f + m, "too many subroutines");
}

// Block members at one location with components of their own, also in per-vertex blocks (piglit vs-tcs-tes-fs-ifc-array-interleave)
static void run_block_components() {
    const std::string h = "#version 150\n#extension GL_ARB_enhanced_layouts : require\n#extension GL_ARB_separate_shader_objects : require\n";
    const auto blk = [](const char* dir, const char* comp, const char* name) { return std::string(dir) + " B { layout(location = 0) " + dir + " vec3 a[6]; layout(location = 0" + comp + ") " + dir + " float b[6]; } " + name + ";\n"; };
    for (int bad = 0; bad < 2; ++bad) {
        const char* comp = bad ? ", component = 2" : ", component = 3";
        Options o;
        o.max_version = 400, o.separate = true, o.max_xfb_buffers = 4;
        Shader v, f;
        Program p;
        const std::string vs = h + "in vec4 pos;\n" + blk("out", comp, "o") + "void main() { gl_Position = pos; for (int i = 0; i < 6; ++i) { o.a[i] = vec3(i); o.b[i] = float(i + 6); } }";
        const std::string fs = h + blk("in", comp, "i") + "out vec4 c; void main() { c = vec4(i.a[5], i.b[2]); }";
        const bool built = compile(Stage::kVertex, vs.data(), vs.size(), o, v) && compile(Stage::kFragment, fs.data(), fs.size(), o, f);
        CHECK(built, "%s%s", L(v.log), L(f.log));
        CHECK(link(v, f, nullptr, 0, p) == !bad, "%d: %s", bad, L(p.log));
    }
}
