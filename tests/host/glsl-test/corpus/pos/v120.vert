#version 120
// 1.20: invariant, centroid, uniform initializers, array ctors, length(), implicit conversions
invariant gl_Position;
invariant varying vec4 v_inv;
centroid varying vec2 v_cent;
varying float v_arr[3];
uniform float u_scale = 2.0;
uniform vec3 u_dirs[2] = vec3[2](vec3(1.0, 0.0, 0.0), vec3(0.0, 1.0, 0.0));
const float kWeights[3] = float[3](0.25, 0.5, 0.25);
attribute vec4 a_bound_pos;
void main() {
    int n = 2;
    float f = n;                // int -> float
    vec3 v = ivec3(1, 2, 3);    // ivec3 -> vec3
    float s = 0.0;
    for (int i = 0; i < kWeights.length(); ++i) {
        v_arr[i] = kWeights[i] * f;
        s += kWeights[i];
    }
    v_inv = vec4(u_dirs[0] * u_scale + u_dirs[1] * s + v, 1);
    v_cent = a_bound_pos.xy * 2;
    gl_Position = a_bound_pos + vec4(n, 1, 0, 0);
}
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
