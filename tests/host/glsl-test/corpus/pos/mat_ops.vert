// Matrix arithmetic: products, compound ops, negation, componentwise ops, equality, column writes
uniform mat4 a, b;
uniform mat3 c;
uniform mat2 d;
void main() {
    mat4 m = a * b;
    m *= a;
    m = m + b - a / 2.0;
    m = -m * 0.5 + 1.0;
    m[1] = vec4(1.0);
    m[2].y = 3.0;
    m[3][2] = 4.0;
    mat3 n = c * c + matrixCompMult(c, c);
    mat2 q = d;
    q++;
    --q;
    bool same = (m == a) || (n != c);
    vec4 v = gl_Vertex * m;
    gl_Position = m * v + vec4(n * v.xyz, same ? 1.0 : 0.0) + vec4(q[0], q[1]);
}
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
