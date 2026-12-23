#version 120
// Constant expressions: sizes from consts and built-in calls, const structs, const folding of built-ins
struct L { vec3 dir; float k; };
const L kLight = L(vec3(0.0, 0.0, 1.0), 0.5);
const int kN = 2 * 3 - 1;
const float kPi = 3.14159265;
const vec2 kRot = vec2(cos(kPi / 4.0), sin(kPi / 4.0));
const int kM = int(floor(sqrt(17.0)));
uniform vec4 u_vals[kN];
uniform float u_k[kM + 1];
void main() {
    float table[kM];
    for (int i = 0; i < kM; ++i) table[i] = u_k[i] * kLight.k;
    gl_FragColor = vec4(kLight.dir * table[3], kRot.x) + u_vals[kN - 1] + vec4(u_k[kM]) +
                   vec4(gl_MaxLights, gl_MaxTextureCoords, gl_MaxDrawBuffers, 0x1F + 010);
}
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
