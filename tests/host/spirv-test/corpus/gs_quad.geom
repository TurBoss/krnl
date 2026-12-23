// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#version 450
// Point to quad of the size in the push constants, coloured by the vertex and the uniform block
layout(points) in;
layout(triangle_strip, max_vertices = 4) out;
layout(location = 0) in vec4 v_col[];
layout(location = 0) out vec4 g_col;
layout(push_constant) uniform PC {
    layout(offset = 32) vec2 size;
} pc;
layout(set = 0, binding = 0) uniform Block {
    vec4 tint;
} u;
void main() {
    for (int i = 0; i < 4; ++i) {
        gl_Position = gl_in[0].gl_Position + vec4(pc.size * vec2(i & 1, i >> 1), 0.0, 0.0);
        g_col = v_col[0] * u.tint;
        EmitVertex();
    }
    EndPrimitive();
}
