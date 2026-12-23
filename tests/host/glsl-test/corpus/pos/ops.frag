// Operators, compound assignments, increments, comparisons, ternary, comma
struct S { vec2 p; int k; };
uniform float uf;
uniform int ui;
uniform vec3 uv;
uniform mat3 um;
void main() {
    float a = uf, b = -a, c = +a;
    a += 1.0; a -= 2.0; a *= 3.0; a /= 4.0;
    int i = ui; i += 1; i -= 2; i *= 3; i /= 4;
    int j = i++ + ++i - i-- - --i;
    vec3 v = uv; v += 1.0; v *= uv; v -= vec3(0.5); v /= 2.0;
    v.xz *= 2.0; v.zyx = v;
    mat3 m = um; m *= um; m += 1.0; m = -m; m = m * 2.0 / 3.0;
    v = m * v; v *= m; v = v * m;
    bool cmp = (a < b) || (a <= c) && !(a > b) ^^ (a >= c);
    bool eq = v == uv && m != um && i == j;
    S s1 = S(vec2(1.0), i), s2 = s1;
    s2.p.y = 3.0;
    bool seq = s1 == s2 || s1 != s2;
    float t = cmp ? a : (eq ? b : c);
    float cm = (a += 1.0, b *= 2.0, a + b);
    vec4 neg = -vec4(v, t);
    gl_FragColor = neg + vec4(float(seq), cm, float(j), float(i - j / 2 * 3));
}
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
