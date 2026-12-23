#version 100
#extension GL_OES_standard_derivatives : enable
precision mediump float;
varying lowp vec4 v_color;
varying highp vec3 v_n[2];
uniform sampler2D u_tex;
uniform samplerCube u_env;
void main() {
    highp vec3 n = normalize(v_n[0]);
    float edge = fwidth(n.x) + dFdx(n.y) + dFdy(n.z);
    vec4 c = v_color * textureCube(u_env, n) + texture2DProj(u_tex, vec3(gl_PointCoord, 1.0)) * edge;
    if (c.a < 0.1) discard;
    gl_FragData[0] = c + vec4(gl_FragCoord.xy, 0.0, 0.0) * (gl_FrontFacing ? 1.0 : 0.0) + vec4(gl_DepthRange.near);
}
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
