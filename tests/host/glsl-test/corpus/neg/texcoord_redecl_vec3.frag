// EXPECT: gl_TexCoord can only be redeclared as an array of vec4
varying vec3 gl_TexCoord[2];
void main() { gl_FragColor = vec4(0.0); }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
