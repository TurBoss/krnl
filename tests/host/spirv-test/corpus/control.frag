// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#version 450
layout(location = 0) flat in int sel;
layout(location = 1) in vec4 val;
layout(location = 0) out vec4 o;
layout(set = 0, binding = 0) uniform U { int n; vec4 k[16]; } u;
float f(float x, int n) {
    float r = 0.0;
    for (int i = 0; i < n; ++i) {
        if (i == 7) break;
        if ((i & 1) == 0) continue;
        r += x * float(i);
        if (r > 100.0) return r;
    }
    return r * 0.5;
}
vec3 g(inout vec3 a, out float b) { b = a.x; a *= 2.0; return a.zyx; }
void main() {
    vec4 r = vec4(0);
    switch (sel) {
    case 0: r = val; break;
    case 1: r = val.wzyx;
    case 2: r += 1.0; break;
    case 5: case 6: { int j = 0; do { r += u.k[j]; j++; } while (j < u.n); } break;
    default: r = vec4(f(val.x, sel)); break;
    }
    int i = 0;
    while (true) {
        if (i >= u.n) break;
        switch (i % 3) { case 0: r.x += 1.0; continue; case 1: r.y += 2.0; break; default: if (r.z > 10.0) { i += 100; } }
        i++;
    }
    vec3 a = val.xyz; float b;
    vec3 c = g(a, b);
    r.xyz += c + a + b;
    for (int x = 0; x < 4; x++) for (int y = 0; y < 4; y++) { if (x == y) continue; r[x] += u.k[x * 4 + y].x; }
    if (r.w < 0.0) discard;
    o = r;
}
