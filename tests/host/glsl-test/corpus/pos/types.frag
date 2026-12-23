#version 120
// All basic, matrix, struct and array types plus constructors
struct Inner { vec2 a; float b[2]; };
struct Outer { Inner in1; mat2 m; ivec3 i; bool f; Inner arr[2]; };
uniform Outer u_outer;
uniform mat2x3 u_m23;
uniform mat3x2 u_m32;
uniform mat2x4 u_m24;
uniform mat4x2 u_m42;
uniform mat3x4 u_m34;
uniform mat4x3 u_m43;
uniform bvec4 u_b4;
uniform ivec2 u_i2;
void main() {
    float f = 1.0;
    vec2 v2 = vec2(f);
    vec3 v3 = vec3(v2, 2.0);
    vec4 v4 = vec4(v3.xy, v2);
    int i = int(3.7);
    ivec4 i4 = ivec4(v4);
    bool b = bool(i);
    bvec3 b3 = bvec3(v3);
    mat2 m2 = mat2(v4);
    mat3 m3 = mat3(v3, v3, v3);
    mat4 m4 = mat4(m3);
    mat3 m3b = mat3(m4);
    mat2x3 m23 = mat2x3(u_m32 * u_m23);  // 2x2 -> 2x3 via 1.20 matrix-from-matrix
    mat4x3 m43 = u_m43;
    mat3x4 m34 = mat3x4(1.0);
    vec3 r3 = u_m23 * vec2(1.0) + vec4(2.0) * u_m34 * mat3(1.0) + (m43 * vec4(1.0));
    vec2 r2 = vec3(1.0) * mat2x3(1.0) * mat2(u_m32);
    vec4 r4 = u_m24 * u_m42 * vec4(1.0) + vec4(m34[2]) + vec4(u_m42[1], m23[0].xy);
    Inner in1 = Inner(v2, float[2](1.0, 2.0));
    Outer o = Outer(in1, m2, ivec3(i4), b, Inner[2](in1, u_outer.in1));
    float arr[3] = float[](1.0, 2.0, 3.0);
    vec4 va[2];
    va[0] = v4; va[1] = vec4(arr[2]);
    gl_FragColor = vec4(r3, r2.x) + r4 + va[1] + vec4(o.in1.a, o.arr[1].b[1], float(o.i.z)) +
                   vec4(m3b[1], float(any(b3)) + float(all(u_b4)) + float(u_i2.y) + float(u_outer.f));
}
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
