#version 120
// Fragment-only built-ins: coordinates, facing, point coord, depth, derivatives, dynamic gl_TexCoord
varying vec4 gl_TexCoord[4];
uniform int unit;
void main() {
    vec4 tc = gl_TexCoord[unit];
    vec2 d = vec2(dFdx(gl_FragCoord.x), dFdy(gl_FragCoord.y)) + fwidth(tc.xy);
    float f = gl_FrontFacing ? 1.0 : 0.5;
    gl_FragColor = vec4(gl_PointCoord, d) * f + gl_Color + gl_SecondaryColor + gl_Fog.color * gl_FogFragCoord;
    gl_FragDepth = gl_FragCoord.z * 0.5 + 0.25;
}
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
