varying vec4 v_misc;
void main() { gl_FragColor = v_misc + gl_TexCoord[2] + gl_Color + gl_SecondaryColor * gl_FogFragCoord; }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
