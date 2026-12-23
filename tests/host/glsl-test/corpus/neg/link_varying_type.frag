// EXPECT: has different types in the vertex and fragment shader
// LINKFAIL
varying vec3 v;
void main() { gl_FragColor = vec4(v, 1.0); }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
