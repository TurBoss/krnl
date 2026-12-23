// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#version 450
layout(location = 0) in vec3 pos;
layout(location = 1) in mat4 inst_xf;
layout(location = 5) in ivec2 ids;
layout(location = 6) in uvec4 flags;
layout(location = 0) out Block { vec4 a; flat int id; noperspective vec2 np; vec3 arr[2]; } vo;
layout(location = 6) centroid out vec4 cen;
layout(location = 7) out float scal[3];
layout(push_constant, row_major) uniform Pc { mat4 vp; mat3x2 m32; } pc;
layout(constant_id = 0) const int K = 2;
const int K2 = K * 3 + 1;
void main() {
    vec4 wp = inst_xf * vec4(pos, 1.0);
    vo.a = wp; vo.id = ids.x + ids.y * K2; vo.np = (pc.m32 * pos).xy; vo.arr[0] = pos; vo.arr[1] = wp.zyx;
    cen = vec4(flags) * 0.5;
    for (int i = 0; i < 3; ++i) scal[i] = float(i * K);
    gl_Position = pc.vp * wp;
    if (flags.x == 7u) return;
    gl_Position.y = -gl_Position.y;
}
