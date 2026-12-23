// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#version 450
layout(location = 0) in vec4 pos;
layout(location = 1) in ivec4 bones;
layout(location = 2) in vec4 weights;
struct Light { vec3 pos; float range; vec4 color; };
layout(std140, set = 0, binding = 0) uniform Skin { mat4 bone[64]; Light lights[4]; float arr[8]; vec3 v3; int count; } skin;
layout(std140, set = 0, binding = 1) uniform Blocks { vec4 v; } blk[3];
layout(row_major, set = 1, binding = 0) uniform RM { mat4 m; mat3x2 m32; } rm;
layout(location = 0) out vec4 col;
void main() {
    mat4 m = skin.bone[bones.x] * weights.x + skin.bone[bones.y] * weights.y + skin.bone[bones.z] * weights.z + skin.bone[bones.w] * weights.w;
    vec4 c = vec4(0);
    for (int i = 0; i < skin.count; ++i) c += skin.lights[i].color * skin.arr[i] / skin.lights[i].range;
    c += blk[0].v + blk[2].v + vec4(skin.v3, skin.arr[bones.x & 7]);
    c.xy += rm.m32 * c.xyz;
    col = c;
    gl_Position = rm.m * (m * pos);
}
