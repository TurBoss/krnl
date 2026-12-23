// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#version 450
layout(location = 0) in vec3 v_n;
layout(location = 1) in vec2 v_uv;
layout(location = 2) in vec3 v_l;
layout(location = 3) flat in int v_id;
layout(set = 0, binding = 1) uniform sampler2D tex;
layout(set = 0, binding = 2) uniform Mat { vec4 diffuse; vec4 spec; float shininess; } mat;
layout(location = 0) out vec4 color;
void main() {
    vec3 n = normalize(v_n), l = normalize(v_l);
    float d = max(dot(n, l), 0.0);
    vec3 h = normalize(l + vec3(0, 0, 1));
    float s = pow(max(dot(n, h), 0.0), mat.shininess);
    vec4 t = texture(tex, v_uv);
    color = t * mat.diffuse * d + mat.spec * s;
    if ((v_id & 1) != 0) color.rgb = color.bgr;
    if (!gl_FrontFacing) color *= 0.5;
}
