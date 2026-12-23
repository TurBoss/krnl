// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#version 450
layout(location = 0) in vec4 p;
layout(location = 1) in uint flags;
layout(location = 0) out vec4 c[3];
layout(location = 3) out float fog;
layout(location = 4) out vec2 comp_a;
layout(location = 4, component = 2) out vec2 comp_b;
out gl_PerVertex { vec4 gl_Position; float gl_PointSize; float gl_ClipDistance[3]; };
layout(constant_id = 0) const int N = 4;
layout(constant_id = 1) const bool USE = true;
layout(constant_id = 2) const float SC = 1.5;
const vec4 tab[4] = vec4[](vec4(1), vec4(2), vec4(3), vec4(4));
vec4 priv[N];
void main() {
    for (int i = 0; i < N; ++i) priv[i] = tab[i & 3] * float(i);
    int k = int(flags & 3u);
    c[0] = priv[k]; c[1] = tab[k] * SC; c[2] = USE ? p : -p;
    c[k % 3].w += 1.0;
    fog = p.z;
    comp_a = p.xy; comp_b = p.zw;
    gl_Position = p;
    gl_PointSize = 1.0;
    gl_ClipDistance[0] = p.x; gl_ClipDistance[1] = p.y; gl_ClipDistance[2] = dot(p, vec4(1));
    bvec4 bb = bvec4(flags & 1u, flags & 2u, flags & 4u, flags & 8u);
    if (any(bb) && !all(bb)) gl_Position.w = 2.0;
    vec4 v = p; v[k] = 9.0; c[0] += v;
    mat2x3 mm = mat2x3(p.xyz, p.zyx); c[1].xyz += mm * p.xy; c[1].xy += p.xyz * mm;
}
