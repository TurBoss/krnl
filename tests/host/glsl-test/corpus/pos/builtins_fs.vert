varying vec4 gl_TexCoord[4];
uniform int n;
void main() {
    gl_Position = ftransform();
    for (int i = 0; i < 4; ++i) gl_TexCoord[i] = gl_MultiTexCoord0 * float(i);
    gl_TexCoord[n] = vec4(1.0);
    gl_FrontColor = gl_Color;
    gl_FrontSecondaryColor = gl_SecondaryColor;
    gl_FogFragCoord = gl_FogCoord;
}
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
