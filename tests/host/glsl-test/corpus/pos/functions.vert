#version 120
// Overloading, prototypes, out/inout, struct and array parameters and returns
struct Ray { vec3 o; vec3 d; };
float f(float x);
vec2 f(vec2 x);
float f(int x) { return float(x) * 3.0; }
Ray make_ray(vec3 o, vec3 d) { return Ray(o, normalize(d)); }
void split(in vec4 v, out vec2 a, out vec2 b) { a = v.xy; b = v.zw; }
void accum(inout float x, const in float k) { x = x * k + 1.0; }
float sum3(float a[3]) { return a[0] + a[1] + a[2]; }
float[3] triple(float x) { return float[3](x, x * 2.0, x * 3.0); }
mat3 basis(vec3 n) {
    vec3 t = abs(n.x) > 0.5 ? vec3(0.0, 1.0, 0.0) : vec3(1.0, 0.0, 0.0);
    vec3 b = normalize(cross(n, t));
    return mat3(cross(b, n), b, n);
}
void main() {
    Ray r = make_ray(gl_Vertex.xyz, gl_Normal);
    vec2 a, b;
    split(gl_Vertex, a, b);
    float x = f(a.x);
    vec2 y = f(b);
    accum(x, 2.0);
    accum(y.y, 3.0);
    float z = f(2);
    float q = sum3(triple(x));
    gl_Position = vec4(basis(r.d) * r.o + vec3(x, y) + vec3(z, q, 0.0), 1.0);
}
float f(float x) { return x * 2.0; }
vec2 f(vec2 x) { return x.yx; }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
