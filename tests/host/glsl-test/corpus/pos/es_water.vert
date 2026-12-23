#version 100
// GLES 2.0 water: precision qualifiers, attributes and varyings
precision highp float;
attribute vec4 a_position;
attribute vec2 a_uv;
uniform mat4 u_mvp;
uniform highp float u_time;
varying mediump vec2 v_uv0;
varying mediump vec2 v_uv1;
varying lowp float v_shade;
void main() {
    vec4 p = a_position;
    p.y += sin(p.x * 0.5 + u_time) * 0.1 + cos(p.z * 0.3 + u_time * 1.3) * 0.05;
    v_uv0 = a_uv + vec2(u_time * 0.02, 0.0);
    v_uv1 = a_uv * 2.0 - vec2(0.0, u_time * 0.03);
    v_shade = 0.75 + 0.25 * p.y;
    gl_Position = u_mvp * p;
}
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
