// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#version 450
// Each invocation draws the triangle to its layer, with dynamic vertex and element indices
layout(triangles, invocations = 4) in;
layout(triangle_strip, max_vertices = 3) out;
layout(location = 0) in Vary {
    vec4 col[2];
} v[];
layout(location = 0) out vec4 g_col;
void main() {
    for (int i = 0; i < 3; ++i) {
        int k = (i + gl_InvocationID) % 3;
        gl_Position = gl_in[k].gl_Position;
        g_col = v[k].col[gl_InvocationID & 1];
        gl_Layer = gl_InvocationID;
        gl_PrimitiveID = gl_PrimitiveIDIn * 4 + gl_InvocationID;
        EmitVertex();
    }
}
