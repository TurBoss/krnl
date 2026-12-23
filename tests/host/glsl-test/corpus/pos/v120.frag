#version 120
invariant varying vec4 v_inv;
centroid varying vec2 v_cent;
varying float v_arr[3];
void main() {
    float a[3] = v_arr;
    gl_FragColor = v_inv + vec4(v_cent, a[0] + a[1], a.length() + v_arr[2]);
}
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
