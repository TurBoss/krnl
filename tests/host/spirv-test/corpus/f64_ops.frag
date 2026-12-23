// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#version 450
layout(location = 0) flat in dvec4 a;
layout(location = 2) flat in dvec4 b;
layout(location = 4) flat in ivec4 i;
layout(location = 0) out vec4 o;
void main() {
    dmat4 m = dmat4(a, b, a * b, a / b);
    dmat3 n = inverse(dmat3(m));
    ivec4 e;
    dvec4 f = frexp(a, e), w, r = modf(b, w);
    double x = determinant(m) + n[1].y + dot(a, b) + length(cross(a.xyz, b.xyz)) + refract(a.xy, b.xy, 0.5lf).x;
    for (int k = 0; k < (i.x & 3); ++k) x += (inverse(m) * ldexp(r, i))[k];
    o = vec4(mix(a, f, lessThan(a, b)) + smoothstep(a, b, w) * sqrt(abs(x)) + dvec4(unpackDouble2x32(a.x), i.xy));
}
