// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#version 450
layout(location = 0) in vec4 v;
layout(location = 0) out vec4 o;
struct S { vec4 a; float b[3]; mat2 m; };
S make(vec4 x) { S s; s.a = x; s.b[0] = x.x; s.b[1] = x.y; s.b[2] = x.z; s.m = mat2(x); return s; }
float sum(S s) { return s.a.x + s.b[0] + s.b[1] + s.b[2] + s.m[1][0]; }
float rec3(float x) { if (x > 1.0) return x * 2.0; else if (x < -1.0) return -x; return x; }
vec4 loopy(vec4 x) { vec4 r = x; for (int i = 0; i < 10; ++i) { r = r * 0.5 + x; if (r.x > 3.0) return r; } return -r; }
void main() {
    S s = make(v);
    float acc = sum(s) + rec3(v.x) + rec3(v.y);
    s.b[int(v.w) & 1] = 7.0;
    o = loopy(v) + vec4(acc) + vec4(s.b[0], s.b[1], s.b[2], 0);
}
