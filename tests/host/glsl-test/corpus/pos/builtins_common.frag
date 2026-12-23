#version 120
// Every 1.20 angle, exponential, common, geometric, matrix and vector relational function
uniform vec4 a, b, c;
uniform float s;
uniform mat3 m;
uniform mat2x3 m23;
void main() {
    vec4 r = radians(a) + degrees(b) + sin(a) + cos(b) + tan(c) + asin(a) + acos(b) + atan(c) + atan(a, b);
    r += pow(a, b) + exp(a) + log(b) + exp2(c) + log2(a) + sqrt(b) + inversesqrt(c);
    r += abs(a) + sign(b) + floor(c) + ceil(a) + fract(b) + mod(a, b) + mod(c, s) + min(a, b) + min(c, s);
    r += max(a, b) + max(c, s) + clamp(a, b, c) + clamp(a, 0.0, s) + mix(a, b, c) + mix(a, b, s);
    r += step(a, b) + step(s, c) + smoothstep(a, b, c) + smoothstep(0.0, s, c);
    float l = length(a) + distance(a, b) + dot(b, c) + length(s);
    vec3 cr = cross(a.xyz, b.xyz) + normalize(c.xyz) + faceforward(a.xyz, b.xyz, c.xyz);
    cr += reflect(a.xyz, normalize(b.xyz)) + refract(a.xyz, normalize(b.xyz), s);
    mat3 mm = matrixCompMult(m, m);
    mat3x2 t = transpose(m23);
    mat3 op = outerProduct(a.xyz, b.xyz);
    mat2x3 op2 = outerProduct(a.xyz, b.xy);
    bvec4 lt = lessThan(a, b), le = lessThanEqual(a, b), gt = greaterThan(a, b), ge = greaterThanEqual(a, b);
    bvec4 eq = equal(a, b), ne = notEqual(ivec4(a), ivec4(b));
    bvec2 bb = equal(bvec2(true, false), not(bvec2(true)));
    bool any_all = any(lt) && all(le) || any(gt) && !all(ge) || any(eq) && any(ne) || all(bb);
    float n1 = noise1(s);
    vec2 n2 = noise2(a.xy);
    vec3 n3 = noise3(a.xyz);
    vec4 n4 = noise4(a);
    gl_FragColor = r + vec4(l, cr) + vec4(mm[0], 1.0) + vec4(t[2], op[1].xy) + vec4(op2[1], float(any_all)) +
                   vec4(n1, n2, n3.x) + n4 + vec4(dFdx(s), dFdy(a.x), fwidth(b.xy));
}
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
