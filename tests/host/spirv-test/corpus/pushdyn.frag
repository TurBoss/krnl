// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#version 450
layout(location = 0) flat in int idx;
layout(location = 1) in vec3 n;
layout(push_constant) uniform Pc { vec4 col[4]; float f[6]; vec3 dir; int mode; } pc;
layout(location = 0) out vec4 o;
void main() {
    vec4 c = pc.col[idx & 3] * pc.f[idx % 6];
    c.xyz *= dot(n, pc.dir);
    if (pc.mode == 2) c = c.wzyx;
    vec3 t = n; t[idx & 1] = 0.0; c.xyz += t;
    o = c;
}
