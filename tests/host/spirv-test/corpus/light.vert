// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#version 450
layout(location = 0) in vec3 pos;
layout(location = 1) in vec3 nrm;
layout(location = 2) in vec2 uv;
layout(set = 0, binding = 0) uniform Xf { mat4 mvp; mat4 model; mat3 nmat; vec4 tint; } xf;
layout(push_constant) uniform Pc { vec4 light; float scale; } pc;
layout(location = 0) out vec3 v_n;
layout(location = 1) out vec2 v_uv;
layout(location = 2) out vec3 v_l;
layout(location = 3) flat out int v_id;
void main() {
    vec4 wp = xf.model * vec4(pos * pc.scale, 1.0);
    v_n = normalize(xf.nmat * nrm);
    v_uv = uv;
    v_l = pc.light.xyz - wp.xyz;
    v_id = gl_VertexIndex + gl_InstanceIndex;
    gl_Position = xf.mvp * vec4(pos, 1.0);
    gl_PointSize = 2.0;
}
