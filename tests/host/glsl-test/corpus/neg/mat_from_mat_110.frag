// EXPECT: constructing a matrix from a matrix requires GLSL 1.20
void main() { mat3 m = mat3(mat2(1.0)); gl_FragColor = vec4(m[0], 1.0); }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
