// EXPECT: declared with different types in the vertex and fragment shader
// LINKFAIL
uniform vec3 u;
void main() { gl_FragColor = vec4(u, 1.0); }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
