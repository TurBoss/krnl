// EXPECT: too many varyings
// LINKFAIL
varying vec4 gl_TexCoord[8];
varying vec4 v[30];
uniform int k;
void main() { gl_FragColor = v[k] + gl_TexCoord[k]; }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
