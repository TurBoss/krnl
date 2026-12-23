#version 100
// ES 1.00 vertex shader: default precision is highp, invariant, struct varyings are not allowed so arrays used
precision mediump int;
invariant gl_Position;
attribute vec3 a_pos;
attribute mediump vec3 a_normal;
uniform mat4 u_mvp;
uniform mat3 u_nrm;
uniform lowp vec4 u_colors[4];
varying lowp vec4 v_color;
varying highp vec3 v_n[2];
void main() {
#ifdef GL_ES
    int idx = int(mod(a_pos.x, 4.0));
#endif
    v_color = u_colors[idx];
    v_n[0] = u_nrm * a_normal;
    v_n[1] = normalize(a_pos);
    gl_PointSize = 1.0;
    gl_Position = u_mvp * vec4(a_pos, 1.0);
}
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
