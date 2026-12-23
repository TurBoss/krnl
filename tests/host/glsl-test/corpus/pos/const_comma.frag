const vec4 v = (vec4(1, 2, 3, 4), vec4(5, 6, 7, 8));
const mat2 m = mat2(1.0, 2.0, 3.0, 4.0);
const vec2 c = m[0, 1];
const float f = c[1, 0];
void main() { gl_FragColor = v + vec4(f, c, 0.0); }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
