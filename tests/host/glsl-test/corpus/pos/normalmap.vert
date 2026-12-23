// Tangent-space normal mapping (bound tangent attribute)
attribute vec3 a_bound_tangent;
varying vec3 v_light;
varying vec3 v_half;
varying vec2 v_uv;
uniform vec3 light_pos;
void main() {
    vec3 n = normalize(gl_NormalMatrix * gl_Normal);
    vec3 t = normalize(gl_NormalMatrix * a_bound_tangent);
    vec3 b = cross(n, t);
    vec3 p = vec3(gl_ModelViewMatrix * gl_Vertex);
    vec3 l = normalize(light_pos - p);
    v_light = vec3(dot(l, t), dot(l, b), dot(l, n));
    vec3 h = normalize(l - normalize(p));
    v_half = vec3(dot(h, t), dot(h, b), dot(h, n));
    v_uv = gl_MultiTexCoord0.xy;
    gl_Position = gl_ModelViewProjectionMatrix * gl_Vertex;
}
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
