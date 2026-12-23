varying vec4 gl_TexCoord[8];
varying vec4 v_c;
uniform int k;
void main() { gl_FragColor = v_c + gl_TexCoord[k]; }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
