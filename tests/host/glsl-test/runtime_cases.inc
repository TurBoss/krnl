// Runtime semantics cases for glsl_test.cc: compile + link + interpret, compare outputs
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

static void run_runtime() {
    using A = std::array<float, 4>;
    const RtCase cases[] = {
        {"swizzle_arith", nullptr,
         "void main() { vec4 a = vec4(1.0, 2.0, 3.0, 4.0); a.xy = a.yx; gl_FragColor = a.wzyx * 2.0; }", A{8, 6, 2, 4}, 0, nullptr},
        {"functions_out_inout_return", nullptr, R"(
float f(float x, out float y, inout float z) {
    y = x * 2.0;
    z += 1.0;
    if (x > 1.0) return 10.0;
    return 20.0;
}
uniform float three;
void main() {
    float y, z = 5.0;
    float r1 = f(three, y, z);
    float y2; float r2 = f(three / 6.0, y2, z);
    gl_FragColor = vec4(r1 + r2, y + y2, z, 0.0);
})", A{30, 7, 7, 0}, 0, [](Run& r) { r.set("three", {3}); }},
        {"out_arg_index_evaluated_before_call", nullptr, R"(#version 120
uniform int u;
void f(inout int i, inout float x) { i = 0; x = 1.0; }
void main() {
    float a[4] = float[](0.0, 0.0, 0.0, 0.0);
    vec4 v = vec4(0.0);
    mat2 m = mat2(0.0);
    int i = u, j = u, k = u;
    f(i, a[i]);
    f(j, v[j]);
    f(k, m[k][1]);
    gl_FragColor = vec4(a[1] - a[0], v.y - v.x, m[1][1] - m[0][1], float(i + j + k));
})", A{1, 1, 1, 0}, 0, [](Run& r) { r.set("u", {1}); }},
        {"dead_call_after_folding", nullptr, R"(#version 120
void undefined_fn();
uniform float val;
void main() {
    if (asin(0.0) != 0.0 || pow(val, 0.0) != 1.0 || pow(1.0, val) != 1.0) undefined_fn();
    gl_FragColor = vec4(asin(0.0), pow(val, 0.0), pow(1.0, val), asin(-0.5));
})", A{0, 1, 1, -0.5235988f}, 1e-5f, [](Run& r) {
             // pow(val, 0.0) and pow(1.0, val) may fold to 1.0, leaving val inactive (GL 4.6 section 7.6)
             uint32_t u, e;
             if (find_uniform(r.p, "val", 3, u, e)) r.set("val", {3});
         }},
        {"loops", nullptr, R"(
uniform int ten;
void main() {
    float s = 0.0;
    for (int i = 0; i < ten; i++) { if (i == 3) continue; if (i == 7) break; s += float(i); }
    int j = 0; float w = 0.0;
    while (j < ten / 2) { j++; if (j == 2) continue; w += 1.0; }
    float d = 0.0; int k = 0;
    do { k++; if (k == 2) continue; d += 10.0; } while (k < ten - 6);
    gl_FragColor = vec4(s, w, d, float(k));
})", A{18, 4, 30, 4}, 0, [](Run& r) { r.set("ten", {10}); }},
        {"nested_return_in_loop", nullptr, R"(
uniform float t0, t1, t2;
float find(float t) {
    for (int i = 0; i < 8; ++i) {
        for (int j = 0; j < 8; ++j) {
            if (float(i * 8 + j) >= t) return float(i * 10 + j);
        }
    }
    return -1.0;
}
void main() { gl_FragColor = vec4(find(t0), find(t1), find(t2), 1.0); })", A{23, -1, 0, 1}, 0,
         [](Run& r) { r.set("t0", {19}), r.set("t1", {100}), r.set("t2", {0}); }},
        {"matrices", nullptr, R"(#version 120
uniform mat2 m2;
void main() {
    vec2 a = m2 * vec2(1.0, 2.0);
    vec2 b = vec2(1.0, 2.0) * m2;
    mat2 t = transpose(m2);
    mat2 p = m2 * t;
    gl_FragColor = vec4(a.y, b.y, p[0][1], t[1][0]);
})", A{10, 11, 14, 2}, 0, [](Run& r) { r.set("m2", {1, 2, 3, 4}); }},
        {"matrix_ctors", nullptr, R"(#version 120
uniform float s; uniform vec4 q;
void main() {
    mat4 m4 = mat4(s);
    mat3 m3 = mat3(m4);
    mat2x3 n = mat2x3(q.xyz, q.w, q.x + s, 6.0);
    vec3 r = n * vec2(1.0, 1.0);
    mat3x2 tn = transpose(n);
    gl_FragColor = vec4(m3[2][2], m3[0][1], r.y, tn[2][1]);
})", A{2, 0, 5, 6}, 0, [](Run& r) { r.set("s", {2}), r.set("q", {1, 2, 3, 4}); }},
        {"dyn_index_local", nullptr, R"(
uniform int idx;
void main() {
    float a[5];
    for (int i = 0; i < 5; ++i) a[i] = float(i * i);
    a[idx] += 100.0;
    float s = 0.0;
    for (int i = 0; i < 5; ++i) s += a[i];
    vec4 v = vec4(1.0, 2.0, 3.0, 4.0);
    v[idx] = 7.0;
    gl_FragColor = vec4(s, a[idx], v.z, v[idx + 1]);
})", A{130, 104, 7, 4}, 0, [](Run& r) { r.set("idx", {2}); }},
        {"uniform_arrays_structs", nullptr, R"(
struct S { vec3 c; float k; };
uniform S arr[3];
uniform int idx;
uniform vec4 u[4];
void main() { gl_FragColor = vec4(arr[idx].c.y, arr[idx].k, u[idx + 1].x, u[3].w); })", A{5, 6, 7, 8}, 0,
         [](Run& r) {
             r.set("idx", {1}), r.set("arr[1].c", {0, 5, 0}), r.set("arr[1].k", {6});
             r.set("u[2]", {7, 0, 0, 0}), r.set("u[3]", {0, 0, 0, 8});
         }},
        {"builtin_light_state", nullptr, R"(
uniform int n;
void main() {
    vec4 c = vec4(0.0);
    for (int i = 0; i < n; ++i) c += gl_LightSource[i].diffuse * gl_FrontMaterial.diffuse;
    gl_FragColor = c + gl_LightModel.ambient;
})", A{1, 2, 3, 0.5f}, 0,
         [](Run& r) {
             r.set("n", {2}), r.set("gl_LightSource[0].diffuse", {1, 0, 0, 0}), r.set("gl_LightSource[1].diffuse", {0, 2, 0, 0});
             r.set("gl_FrontMaterial.diffuse", {1, 1, 1, 1}), r.set("gl_LightModel.ambient", {0, 0, 3, 0.5f});
         }},
        {"short_circuit_side_effects", nullptr, R"(
float g = 0.0;
bool bump() { g += 1.0; return true; }
uniform float zero;
void main() {
    bool a = (zero > 1.0) && bump();
    bool b = (zero < 1.0) || bump();
    bool c = (zero < 1.0) && bump();
    float t = zero > 0.5 ? (g += 10.0) : (g += 100.0);
    gl_FragColor = vec4(g, t, float(a) + float(b) * 2.0 + float(c) * 4.0, 0.0);
})", A{101, 101, 6, 0}, 0, [](Run& r) { r.set("zero", {0}); }},
        {"int_bool_ops", nullptr, R"(
uniform int a, b;
void main() {
    int q = a / b;
    int r = a - (a / 3) * 3;
    bool lt = b < a;
    bvec2 bv = bvec2(a > 5, b > 0);
    ivec2 iv = ivec2(a, b) * 2;
    gl_FragColor = vec4(float(q), float(r), float(lt) + float(bv.y), float(iv.x + iv.y));
})", A{-3, 1, 1, 10}, 0, [](Run& r) { r.set("a", {7}), r.set("b", {-2}); }},
        {"trig_runtime", nullptr,
         "uniform vec4 x;\nvoid main() { gl_FragColor = vec4(asin(x.x), acos(x.y), atan(x.z), atan(x.w, -2.0)); }",
         A{0.30469265f, 2.2142974f, 1.1071487f, -2.6779451f}, 1e-5f, [](Run& r) { r.set("x", {0.3f, -0.6f, 2.0f, -1.0f}); }},
        {"trig_runtime2", nullptr,
         "uniform vec4 x;\nvoid main() { gl_FragColor = vec4(tan(x.x), atan(x.y), atan(x.z, x.w), exp(x.x) + log(x.z)); }",
         A{std::tan(0.4f), std::atan(-0.1f), std::atan2(3.0f, 0.0f), std::exp(0.4f) + std::log(3.0f)}, 1e-5f,
         [](Run& r) { r.set("x", {0.4f, -0.1f, 3.0f, 0.0f}); }},
        {"texture_lookups", nullptr, R"(
uniform sampler2D t0; uniform sampler2D t1; uniform sampler2DShadow sh; uniform samplerCube cube;
uniform vec4 c;
void main() {
    vec4 a = texture2D(t1, c.xy);
    vec4 b = texture2DProj(t0, c.xyw);
    vec4 d = texture2D(t0, c.xy, 0.5);
    vec4 s = shadow2D(sh, c.xyz);
    gl_FragColor = vec4(a.x + a.w, b.y, d.z, s.w);
})", A{1.5f, 0.0625f, 50.25f, 12}, 1e-6f, [](Run& r) { r.set("c", {0.5f, 0.25f, 2.0f, 4.0f}); }},
        {"vs_attribs_ftransform_varyings", R"(
attribute vec3 extra;
varying vec4 v;
void main() {
    gl_Position = ftransform();
    v = vec4(extra, 1.0) + gl_Vertex;
    gl_TexCoord[2] = vec4(5.0);
    gl_FrontColor = gl_Color;
})", "varying vec4 v;\nvoid main() { gl_FragColor = v + gl_TexCoord[2] + gl_Color; }", A{16.5f, 27.5f, 38.5f, 7.5f}, 0,
         [](Run& r) {
             r.attribs[0] = {1, 2, 3, 1}, r.attribs[7] = {10, 20, 30, 1}, r.attribs[3] = {0.5f, 0.5f, 0.5f, 0.5f};
             r.set("gl_ModelViewProjectionMatrix", {2, 0, 0, 0, 0, 2, 0, 0, 0, 0, 2, 0, 0, 0, 0, 2});
         }},
        {"out_arg_conversion_index", R"(#version 120
uniform int u = 1;
varying vec4 v;
void f(inout int i, out int x) { x = 4; i = 0; }
void main() {
    gl_Position = gl_Vertex;
    vec4 value = vec4(0.0);
    int i = u;
    f(i, value[i]);
    v = value;
})", "varying vec4 v;\nvoid main() { gl_FragColor = v; }", A{0, 4, 0, 0}, 0, nullptr},
        {"uniform_initializer_other_stage", "#version 120\nuniform vec4 color = vec4(0.0, 1.0, 0.5, 0.25);\n"
         "void main() { gl_Position = gl_Vertex; }",
         "uniform vec4 color;\nvoid main() { gl_FragColor = color; }", A{0, 1, 0.5f, 0.25f}, 0, nullptr},
        {"pragma_invariant_all", "#version 120\n#pragma STDGL invariant(all)\nvarying float var;\n"
         "void main() { var = 1.0; gl_Position = gl_Vertex; }",
         "#version 120\ninvariant varying float var;\nvoid main() { gl_FragColor = vec4(0.0, var, 0.0, 1.0); }",
         A{0, 1, 0, 1}, 0, nullptr},
        {"conversions_120", nullptr, R"(#version 120
uniform int i;
void main() { float f = i; vec2 v = ivec2(i, 2 * i); float r = i + 0.5; gl_FragColor = vec4(f, v.y, r, max(i, 1.5)); })",
         A{3, 6, 3.5f, 3}, 0, [](Run& r) { r.set("i", {3}); }},
        {"array_ops_120", nullptr, R"(#version 120
uniform float s;
float sum(float a[3]) { return a[0] + a[1] + a[2]; }
void main() {
    float a[3] = float[3](s, 2.0 * s, 3.0 * s);
    float b[3];
    b = a;
    b[1] = 10.0;
    gl_FragColor = vec4(sum(a), sum(b), float(a == b), float(a.length()));
})", A{6, 14, 0, 3}, 0, [](Run& r) { r.set("s", {1}); }},
        {"struct_locals", nullptr, R"(
struct P { vec2 xy; float w[2]; };
uniform float s;
P make(float k) { P p; p.xy = vec2(k, k + 1.0); p.w[0] = k * 2.0; p.w[1] = k * 3.0; return p; }
void main() { P p = make(s); P q = p; q.w[1] = 0.0; gl_FragColor = vec4(p.xy.y, p.w[1], float(p == q), q.w[0]); })",
         A{3, 6, 0, 4}, 0, [](Run& r) { r.set("s", {2}); }},
        {"fragcoord_frontfacing", nullptr,
         "void main() { gl_FragColor = vec4(gl_FragCoord.xy, gl_FrontFacing ? 1.0 : -1.0, 0.0); }", A{3, 4, -1, 0}, 0, nullptr},
        {"inout_aliasing", nullptr, R"(
void swap(inout vec2 a, inout vec2 b) { vec2 t = a; a = b; b = t; }
uniform vec2 p;
void main() { vec2 x = p, y = p.yx; swap(x, y); swap(x.yx, y); gl_FragColor = vec4(x, y); })", A{5, 1, 1, 5}, 0,
         [](Run& r) { r.set("p", {1, 5}); }},
        {"deep_call_chain_return", nullptr, R"(
uniform float u;
float f24(float x) { for (int i = 0; i < 4; ++i) if (float(i) >= x) return float(i); return -1.0; }
float f23(float x) { return f24(x) + 1.0; }
float f22(float x) { return f23(x) + 1.0; }
float f21(float x) { return f22(x) + 1.0; }
float f20(float x) { return f21(x) + 1.0; }
float f19(float x) { return f20(x) + 1.0; }
float f18(float x) { return f19(x) + 1.0; }
float f17(float x) { return f18(x) + 1.0; }
float f16(float x) { return f17(x) + 1.0; }
float f15(float x) { return f16(x) + 1.0; }
float f14(float x) { return f15(x) + 1.0; }
float f13(float x) { return f14(x) + 1.0; }
float f12(float x) { return f13(x) + 1.0; }
float f11(float x) { return f12(x) + 1.0; }
float f10(float x) { return f11(x) + 1.0; }
float f9(float x) { return f10(x) + 1.0; }
float f8(float x) { return f9(x) + 1.0; }
float f7(float x) { return f8(x) + 1.0; }
float f6(float x) { return f7(x) + 1.0; }
float f5(float x) { return f6(x) + 1.0; }
float f4(float x) { return f5(x) + 1.0; }
float f3(float x) { return f4(x) + 1.0; }
float f2(float x) { return f3(x) + 1.0; }
float f1(float x) { return f2(x) + 1.0; }
void main() { gl_FragColor = vec4(f1(u), f12(u + 1.0), f23(u * 9.0), 0.0); })", A{25, 15, 0, 0}, 0, [](Run& r) { r.set("u", {2}); }},
        {"const_array_dynamic", nullptr, R"(#version 120
const float k[3] = float[3](1.0, 2.0, 4.0);
uniform int i;
void main() { gl_FragColor = vec4(k[i], k[i - 1], k.length(), 0.0); })", A{4, 2, 3, 0}, 0, [](Run& r) { r.set("i", {2}); }},
        {"common_runtime", nullptr,
         "uniform vec4 x;\nvoid main() { gl_FragColor = vec4(mod(x.x, 2.0), mod(x.y, 3.0), step(0.3, x.z), smoothstep(0.0, 1.0, x.w)); }",
         A{1.5f, 2, 0, 0.5f}, 1e-6f, [](Run& r) { r.set("x", {7.5f, -1.0f, 0.25f, 0.5f}); }},
        {"geometric_runtime", nullptr, R"(
uniform vec3 n;
void main() {
    vec3 I = normalize(vec3(1.0, -1.0, 0.0));
    gl_FragColor = vec4(reflect(I, n).y, length(cross(vec3(1.0, 0.0, 0.0), n)), distance(n, vec3(0.0)), dot(n, vec3(2.0, 3.0, 4.0)));
})", A{0.70710678f, 1, 1, 3}, 1e-6f, [](Run& r) { r.set("n", {0, 1, 0}); }},
        {"matrix_dyn_column", nullptr, "uniform mat3 m; uniform int i;\nvoid main() { gl_FragColor = vec4(m[i], m[i][i]); }",
         A{4, 5, 6, 5}, 0, [](Run& r) { r.set("m", {1, 2, 3, 4, 5, 6, 7, 8, 9}), r.set("i", {1}); }},
        {"nested_same_function", nullptr,
         "uniform float s;\nfloat sq(float x) { return x * x; }\nvoid main() { gl_FragColor = vec4(sq(sq(s) + sq(2.0 * s))); }",
         A{25, 25, 25, 25}, 0, [](Run& r) { r.set("s", {1}); }},
        {"early_return_main", nullptr, R"(
uniform float k;
void main() { gl_FragColor = vec4(1.0); if (k > 0.0) { gl_FragColor = vec4(2.0); return; } gl_FragColor = vec4(3.0); })",
         A{2, 2, 2, 2}, 0, [](Run& r) { r.set("k", {1}); }},
        {"implicit_array_size", nullptr, "uniform vec4 arr[];\nvoid main() { gl_FragColor = arr[3]; }", A{1, 2, 3, 4}, 0,
         [](Run& r) { r.set("arr[3]", {1, 2, 3, 4}); }},
        {"es_precision", "#version 100\nattribute vec4 pos;\nvarying mediump vec2 uv;\nvoid main() { uv = pos.xy * 0.5; gl_Position = pos; }",
         "#version 100\nprecision mediump float;\nvarying vec2 uv;\nuniform sampler2D tex;\n"
         "void main() { gl_FragColor = vec4((texture2D(tex, uv) + vec4(uv, 0.0, 0.0)).xy, 0.0, 1.0); }",
         A{2, 4, 0, 1}, 0, [](Run& r) { r.attribs[0] = {2, 4, 0, 1}; }},
        {"uniform_bool_normalize", nullptr, R"(
uniform bool b; uniform bvec2 bb;
void main() { gl_FragColor = vec4(b ? 1.0 : 2.0, float(bb.y), float(any(bb)), float(b == true)); })", A{1, 1, 1, 1}, 0,
         [](Run& r) { r.set("b", {1}), r.set("bb", {0, 1}); }},
        {"post_increment", nullptr, R"(
uniform int s;
void main() { int i = s; int a = i++; int b = ++i; float f = 1.5; f--; gl_FragColor = vec4(float(a), float(b), float(i), f); })",
         A{4, 6, 6, 0.5f}, 0, [](Run& r) { r.set("s", {4}); }},
        {"while_decl_and_comma", nullptr, R"(
uniform int s;
void main() { int i = 0, n = 0; while (i < s) { i++, n += 2; } float x = (n > 3 ? 1.0 : 0.0, float(n)); gl_FragColor = vec4(float(i), x, 0.0, 1.0); })",
         A{3, 6, 0, 1}, 0, [](Run& r) { r.set("s", {3}); }},
        {"inout_array_elem_side_effect", nullptr, R"(
void twice(inout float x) { x *= 2.0; }
void set(out float x, float v) { x = v; }
uniform int s;
void main() {
    float a[4];
    for (int i = 0; i < 4; ++i) a[i] = float(i + 1);
    int i = s;
    twice(a[i++]);
    set(a[i], 10.0);
    twice(a[s - 1]);
    gl_FragColor = vec4(a[0], a[1], a[2], float(i));
})", A{2, 4, 10, 2}, 0, [](Run& r) { r.set("s", {1}); }},
        {"call_in_condition_and_nested_return", nullptr, R"(
uniform int lim;
int cnt = 0;
bool more(int i) { cnt++; return i < lim; }
float pick(float x) {
    if (x > 2.0) {
        for (int k = 0; k < 10; ++k) {
            if (float(k) > x) { if (k > 4) return 100.0; return float(k); }
        }
        return -1.0;
    } else if (x < 0.0) return -5.0;
    return x * 10.0;
}
void main() {
    int i = 0;
    while (more(i)) i++;
    gl_FragColor = vec4(float(cnt), pick(3.5), pick(-1.0) + pick(1.0), pick(20.0) + pick(4.5));
})", A{4, 4, 5, 99}, 0, [](Run& r) { r.set("lim", {3}); }},
        {"nested_break", nullptr, R"(
uniform int n;
void main() {
    float s = 0.0;
    for (int i = 0; i < n; ++i) {
        for (int j = 0; j < n; ++j) {
            if (j > i) break;
            if (j == 1) continue;
            s += 1.0;
        }
        if (i == 3) break;
    }
    gl_FragColor = vec4(s);
})", A{7, 7, 7, 7}, 0, [](Run& r) { r.set("n", {6}); }},
        {"nonsquare_matrices", nullptr, R"(#version 120
uniform mat2x3 m;   // 2 columns, 3 rows
uniform mat3x2 n;   // 3 columns, 2 rows
void main() {
    vec3 a = m * vec2(1.0, 2.0);
    vec2 b = vec3(1.0, 1.0, 1.0) * m;
    mat2 p = n * m;
    mat3 q = m * n;
    gl_FragColor = vec4(a.z + b.y, p[1][0], q[2][2], m[1].y);
})", A{30, 49, 51, 5}, 0,
         [](Run& r) { r.set("m", {1, 2, 3, 4, 5, 6}), r.set("n", {1, 2, 3, 4, 5, 6}); }},
        {"swizzle_compound", nullptr, R"(
uniform vec4 u;
void main() {
    vec4 v = u;
    v.zx += vec2(10.0, 20.0);
    v.wy *= v.xx;
    v.yzw = v.wzy;
    vec3 t = v.xyz;
    t.xy = t.yx;
    gl_FragColor = vec4(t, v.w);
})", A{84, 21, 13, 42}, 0, [](Run& r) { r.set("u", {1, 2, 3, 4}); }},
        {"texture_proj_bias", nullptr, R"(
uniform sampler2D t0; uniform sampler2D t1; uniform sampler1D t2; uniform samplerCube cb;
uniform vec4 c;
void main() {
    vec4 a = texture2DProj(t1, c, 0.5);
    vec4 b = texture1DProj(t2, c);
    vec4 d = textureCube(cb, c.xyz);
    gl_FragColor = vec4(a.x, a.z, b.x, d.y + d.w);
})", A{0.125f, 50.5f, 0.125f, 1 + 2}, 1e-6f, [](Run& r) { r.set("c", {0.5f, 1.0f, 2.0f, 4.0f}); }},
        {"global_init_order", nullptr, R"(
uniform vec4 u;
vec4 g1 = u * 2.0;
vec4 g2 = g1 + 1.0;
float g3;
void main() { g3 = g2.x; g1 = vec4(0.0); gl_FragColor = vec4(g1.x, g2.y, g3, u.w); })", A{0, 5, 3, 4}, 0,
         [](Run& r) { r.set("u", {1, 2, 3, 4}); }},
        {"int_semantics", nullptr, R"(
uniform int a, b;
void main() {
    int q = a / b, r = a - b * (a / b);
    int n = -a;
    ivec2 v = ivec2(a, b) / 2;
    float f = float(a) / float(b);
    gl_FragColor = vec4(float(q), float(r), float(n + v.x + v.y), f);
})", A{-2, 1, -7 + 3 - 1, -2.3333333f}, 1e-6f, [](Run& r) { r.set("a", {7}), r.set("b", {-3}); }},
        {"struct_arrays_assign", nullptr, R"(#version 120
struct E { float v[2]; vec2 p; };
uniform int k;
void main() {
    E a[3];
    for (int i = 0; i < 3; ++i) { a[i].v[0] = float(i); a[i].v[1] = float(i * 2); a[i].p = vec2(float(i)); }
    E t = a[k];
    a[k] = a[0];
    a[0] = t;
    bool same = a[1] == a[1] && !(a[0] == a[2]);
    gl_FragColor = vec4(a[0].v[1], a[k].p.x, a[2].v[1], float(same));
})", A{4, 0, 0, 1}, 0, [](Run& r) { r.set("k", {2}); }},
        {"discard_in_function", nullptr, R"(
uniform float t;
void maybe(float x) { if (x > 0.5) discard; }
void main() { gl_FragColor = vec4(1.0); maybe(t); gl_FragColor = vec4(2.0); })", A{2, 2, 2, 2}, 0,
         [](Run& r) { r.set("t", {0.25f}); }},
        {"precision_es_ops", "#version 100\nattribute vec4 pos;\nvoid main() { gl_Position = pos; }",
         "#version 100\nprecision mediump float;\nuniform lowp vec4 c;\nuniform mediump int i;\n"
         "void main() { highp float h = c.x * float(i); gl_FragColor = vec4(h, clamp(c.y, 0.0, 1.0), mod(c.z, 2.0), 1.0); }",
         A{6, 1, 1, 1}, 1e-6f, [](Run& r) { r.set("c", {2, 5, 3, 0}), r.set("i", {3}); }},
        // Constant arrays indexed dynamically are read-only constant buffer data
        {"const_array_dyn_index", nullptr, R"(#version 120
uniform int u;
const float k[5] = float[](1.5, 2.5, 3.5, 4.5, 5.5);
const vec2 p[3] = vec2[](vec2(1.0, -1.0), vec2(2.0, -2.0), vec2(3.0, -3.0));
void main() { gl_FragColor = vec4(k[u], k[u + 2], p[u].y, p[2 - u].x); })", A{2.5, 4.5, -2, 2}, 0, [](Run& r) { r.set("u", {1}); }},
        {"init_only_array_dyn_index", nullptr, R"(#version 120
uniform int u;
void main() {
    vec4 t[4] = vec4[](vec4(1.0, 2.0, 3.0, 4.0), vec4(5.0, 6.0, 7.0, 8.0), vec4(9.0), vec4(-1.0, -2.0, -3.0, -4.0));
    float s = 0.0;
    for (int i = 0; i < u; ++i) s += t[i].w;
    gl_FragColor = vec4(t[u].xz, s, t[u - 1].y);
})", A{-1, -3, 21, 9}, 0, [](Run& r) { r.set("u", {3}); }},
        {"init_then_written_array", nullptr, R"(#version 120
uniform int u;
void main() {
    float a[3] = float[](1.0, 2.0, 3.0);
    a[u] = 9.0;
    gl_FragColor = vec4(a[0], a[1], a[2], a[2 - u]);
})", A{1, 9, 3, 9}, 0, [](Run& r) { r.set("u", {1}); }},
        {"init_array_out_arg", nullptr, R"(#version 120
uniform int u;
void f(out float x) { x = 7.0; }
void main() {
    float a[3] = float[](1.0, 2.0, 3.0);
    f(a[2]);
    gl_FragColor = vec4(a[u], a[u + 1], 0.0, 0.0);
})", A{2, 7, 0, 0}, 0, [](Run& r) { r.set("u", {1}); }},
        {"const_matrix_int_bool_arrays", nullptr, R"(#version 120
uniform int u;
const mat2 m[2] = mat2[](mat2(1.0, 2.0, 3.0, 4.0), mat2(5.0, 6.0, 7.0, 8.0));
const int n[3] = int[](10, 20, 30);
const bool b[3] = bool[](false, true, false);
void main() { gl_FragColor = vec4(m[u][1][0], m[u - 1][0][1], float(n[u + 1]), b[u] ? 1.0 : -1.0); })", A{7, 2, 30, 1}, 0,
         [](Run& r) { r.set("u", {1}); }},
    };
    for (const RtCase& c : cases) {
        Run r;
        if (!r.build(c.vs ? c.vs : kPassVs, c.fs)) {
            CHECK(false, "runtime %s: build failed", c.name);
            continue;
        }
        if (c.setup) c.setup(r);
        const bool ran = r.exec({3, 4, 0, 1}, false);
        CHECK(ran, "runtime %s: interpreter failed", c.name);
        if (!ran) continue;
        CHECK(near4(r.color, c.expect, c.tol), "runtime %s: got (%g %g %g %g) expected (%g %g %g %g)", c.name, r.color[0],
              r.color[1], r.color[2], r.color[3], c.expect[0], c.expect[1], c.expect[2], c.expect[3]);
        if (verbose) {
            dump_module(c.name, r.p.vs);
            dump_module(c.name, r.p.fs);
        }
    }
    {
        // The constant array goes to constant buffer 0 after the uniforms, no temp array, shared by both reads
        Run r;
        const bool ok = r.build(kPassVs, "#version 120\nuniform int u;\nuniform vec4 c;\nconst vec4 k[3] = vec4[](vec4(1.0), vec4(2.0), vec4(3.0, 4.0, 5.0, 6.0));\n"
                                         "void main() { gl_FragColor = c + k[u] + k[2 - u]; }\n");
        CHECK(ok, "const array placement build");
        if (ok) {
            const Module& m = r.p.fs;
            uint32_t rel = 0;
            for (const Inst& in : m.code)
                for (const Src& s : in.src) rel += s.file == File::kConst && s.rel != kNoRel;
            CHECK(m.arrays.empty() && rel == 2 && r.p.uniform_vec4s[1] == 5 && r.p.defaults[1].size() == 20 &&
                      bf(r.p.defaults[1][16 + 2]) == 5.0f,
                  "const array placement: arrays %zu rel reads %u slots %u", m.arrays.size(), rel, r.p.uniform_vec4s[1]);
        }
    }
    {
        // Corpus lighting shader against a hand-computed Blinn-Phong reference
        Run r;
        const bool ok = r.build(read_file(g_corpus + "/pos/lighting.vert"), read_file(g_corpus + "/pos/lighting.frag"));
        CHECK(ok, "lighting build");
        if (ok) {
            const std::initializer_list<float> id4 = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
            r.set("gl_ModelViewMatrix", id4), r.set("gl_ModelViewProjectionMatrix", id4), r.set("gl_TextureMatrix[0]", id4);
            r.set("gl_NormalMatrix", {1, 0, 0, 0, 1, 0, 0, 0, 1});
            r.set("num_lights", {1}), r.set("gl_LightSource[0].position", {0, 0, 5, 1});
            r.set("gl_LightSource[0].constantAttenuation", {1}), r.set("gl_LightSource[0].linearAttenuation", {0.1f});
            r.set("gl_LightSource[0].spotCutoff", {180});
            r.set("gl_FrontLightProduct[0].ambient", {0.1f, 0.1f, 0.1f, 1}), r.set("gl_FrontLightProduct[0].diffuse", {0.5f, 0.5f, 0.5f, 1});
            r.set("gl_FrontLightProduct[0].specular", {1, 1, 1, 1}), r.set("gl_FrontMaterial.shininess", {16});
            r.set("gl_FrontLightModelProduct.sceneColor", {0.05f, 0.05f, 0.05f, 1});
            r.attribs[0] = {0, 0, -1, 1}, r.attribs[2] = {0, 0, 1, 1}, r.attribs[3] = {1, 1, 1, 1}, r.attribs[8] = {0.5f, 0.5f, 0, 1};
            // att = 1 / (1 + 0.1 * 6), (ambient + diffuse + specular) * att + scene = 1.05, times texture x 0.5
            CHECK(r.exec({0, 0, 0, 1}, true) && std::fabs(r.color[0] - 0.525f) < 1e-5f, "lighting result %g", r.color[0]);
        }
    }
    // Vertex outputs and FS side effects
    {
        Run r;
        const bool ok = r.build(R"(
attribute vec3 extra;
void main() { gl_Position = ftransform(); gl_ClipVertex = vec4(1.0, 2.0, 3.0, 1.0); gl_PointSize = 4.0; })", kDefFs);
        CHECK(ok, "clip vertex build");
        if (ok) {
            r.set("gl_ClipPlane[0]", {1, 0, 0, 0}), r.set("gl_ClipPlane[5]", {0, 0, 1, -1});
            CHECK(r.exec(), "clip vertex exec");
            CHECK(r.vs_output(Sem::kClipDist, 0)[0] == 1.0f && r.vs_output(Sem::kClipDist, 1)[1] == 2.0f,
                  "clip distances %g %g", r.vs_output(Sem::kClipDist, 0)[0], r.vs_output(Sem::kClipDist, 1)[1]);
            CHECK(r.vs_output(Sem::kPointSize)[0] == 4.0f, "point size");
            CHECK((r.p.flags & kPrgClipVertex) && (r.p.flags & kPrgPointSize), "program flags 0x%x", r.p.flags);
        }
    }
    {
        Run r;
        const bool ok = r.build(kPassVs, R"(
uniform float k;
void main() {
    if (k > 1.0) { gl_FragData[1] = vec4(k); gl_FragData[0] = vec4(1.0, 2.0, 3.0, 4.0); }
    else discard;
})");
        CHECK(ok, "fragdata build");
        if (ok) {
            r.set("k", {2});
            CHECK(r.exec() && !r.killed && near4(r.frag_data[0], {1, 2, 3, 4}, 0) && near4(r.frag_data[1], {2, 2, 2, 2}, 0),
                  "fragdata outputs");
            r.set("k", {0});
            CHECK(r.exec() && r.killed, "discard");
            CHECK(r.p.color_outputs == 3 && (r.p.flags & kPrgDiscard) && (r.p.flags & kPrgFragData), "fragdata flags 0x%x 0x%x", r.p.color_outputs, r.p.flags);
        }
    }
    {
        // Attribute location assignment: built-in aliasing, bindings and auto-assignment
        Run r;
        const bool ok = r.build(R"(
attribute vec4 pos; attribute mat3 m; attribute float w; attribute vec2 extra;
void main() { gl_Position = pos + vec4(m * gl_Normal, w) + vec4(extra, 0.0, 0.0) + gl_MultiTexCoord1; })", kDefFs);
        CHECK(ok, "attrib build");
        if (ok) {
            CHECK(find_attrib(r.p, "pos", 3) == 0 && find_attrib(r.p, "extra", 5) == 7 && find_attrib(r.p, "gl_Normal", 9) == 2 &&
                      find_attrib(r.p, "gl_MultiTexCoord1", 17) == 9,
                  "attrib locations pos=%d extra=%d", find_attrib(r.p, "pos", 3), find_attrib(r.p, "extra", 5));
            const int32_t m = find_attrib(r.p, "m", 1), w = find_attrib(r.p, "w", 1);
            CHECK(m == 3 && w == 1, "auto locations m=%d w=%d", m, w);
        }
    }
    {
        // Uniform layout sharing across stages and initializer defaults
        Run r;
        const bool ok = r.build("#version 120\nuniform vec4 shared;\nuniform mat3 vm = mat3(2.0);\nvoid main() { gl_Position = shared + vec4(vm[1], 0.0); }",
                                "#version 120\nuniform float fo;\nuniform vec4 shared;\nuniform sampler2D tx;\n"
                                "void main() { gl_FragColor = shared * fo + texture2D(tx, vec2(0.0)); }");
        CHECK(ok, "layout build");
        if (ok) {
            uint32_t u, e;
            CHECK(find_uniform(r.p, "shared", 6, u, e) && r.p.uniforms[u].stages == 3, "shared uniform in both stages");
            CHECK(find_uniform(r.p, "vm", 2, u, e) && r.p.uniforms[u].has_init &&
                      r.p.uniforms[u].offset[1] == kNoSlot && bf(r.p.defaults[0][r.p.uniforms[u].offset[0] + 4 + 1]) == 2.0f,
                  "uniform initializer");
            CHECK(find_uniform(r.p, "tx", 2, u, e) && r.p.uniforms[u].sampler == 0 && r.p.samplers.size() == 1 &&
                      r.p.samplers[0].target == TexTarget::k2D,
                  "sampler index");
            // per stage: shared + vm in the vertex stage, fo + shared in the fragment stage
            CHECK(r.p.uniform_vec4s[0] == 4 && r.p.uniform_vec4s[1] == 2, "uniform size %u %u", r.p.uniform_vec4s[0],
                  r.p.uniform_vec4s[1]);
        }
    }
    {
        // Scalars and vectors share slots, largest first into the fullest slot they fit; arrays and matrices do not
        Run r;
        const bool ok = r.build(kPassVs, "#version 120\nuniform float a;\nuniform vec3 b;\nuniform vec2 c, d;\nuniform float e;\n"
                                         "uniform bool f;\nuniform float g[2];\nuniform int i;\n"
                                         "void main() { vec4 x = vec4(b[i], c.yx, a);\n"
                                         "  if (f) x += vec4(d, e, g[i]);\n"
                                         "  gl_FragColor = x; }");
        CHECK(ok, "packed build");
        if (ok) {
            auto off = [&](const char* n) {
                uint32_t u, e;
                return find_uniform(r.p, n, strlen(n), u, e) ? r.p.uniforms[u].offset[1] : kNoSlot - 1;
            };
            // g[2] takes slots 0-1; b 2.xyz, a 2.w; c 3.xy, d 3.zw; e 4.x, f 4.y, i 4.z
            CHECK(off("g") == 0 && off("b") == 8 && off("a") == 11 && off("c") == 12 && off("d") == 14 && off("e") == 16 &&
                      off("f") == 17 && off("i") == 18 && r.p.uniform_vec4s[1] == 5 && r.p.uniform_vec4s[0] == 0 &&
                      r.p.spare[1] == 19 && r.p.spare[0] == kNoSlot,
                  "packed layout g %u b %u a %u c %u d %u e %u f %u i %u, %u slots", off("g"), off("b"), off("a"), off("c"),
                  off("d"), off("e"), off("f"), off("i"), r.p.uniform_vec4s[1]);
            r.set("a", {1}), r.set("b", {2, 3, 4}), r.set("c", {5, 6}), r.set("d", {7, 8}), r.set("e", {9}), r.set("f", {1}),
                r.set("g", {10, 11}), r.set("i", {1});
            const bool ran = r.exec();
            CHECK(ran && near4(r.color, {3 + 7, 6 + 8, 5 + 9, 1 + 11}, 0), "packed values (%g %g %g %g)", r.color[0], r.color[1],
                  r.color[2], r.color[3]);
        }
    }
    {
        // Each stage has its own buffer (piglit glsl-uniform-interstage-limits): both stages at the limit link
        Options o;
        o.max_uniform_vec4s = 16;
        // the test's array size: a stage's components / 4 less one vec4 for the scalars
        const uint32_t vec4s = stage_uniform_components(o) / 4 - 1;
        auto prog = [&](uint32_t nv, uint32_t nf) {
            const std::string vs = "uniform vec4 vsu[" + std::to_string(nv) + "];\nuniform int vslen;\nuniform float delta;\n"
                                   "varying float res;\nvoid main() { res = 0.75;\n"
                                   "  for (int i = 0; i < vslen; i++) if (vsu[i] - delta != vec4(i)) res = 0.25;\n"
                                   "  gl_Position = gl_Vertex; }\n";
            const std::string fs = "uniform vec4 fsu[" + std::to_string(nf) + "];\nuniform int fslen;\nuniform float delta;\n"
                                   "varying float res;\nvoid main() { gl_FragColor = vec4(0.0, res, 0.75, 0.0);\n"
                                   "  for (int i = 0; i < fslen; i++) if (fsu[i] - delta != vec4(i)) gl_FragColor.z = 0.25; }\n";
            Shader a, b;
            Program p;
            return compile(Stage::kVertex, vs.data(), vs.size(), o, a) && compile(Stage::kFragment, fs.data(), fs.size(), o, b) &&
                   link(a, b, nullptr, 0, p) && p.uniform_vec4s[0] == nv + 1 && p.uniform_vec4s[1] == nf + 1;
        };
        CHECK(vec4s == 15 && prog(vec4s, vec4s) && !prog(16, 1) && !prog(1, 16), "per-stage uniform limits");
    }
}
