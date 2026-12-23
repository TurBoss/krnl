// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#version 450
// Clip distances passed through in a loop, the second one negated; strips ended by hand
layout(triangles) in;
layout(line_strip, max_vertices = 6) out;
in gl_PerVertex {
    vec4 gl_Position;
    float gl_ClipDistance[2];
} gl_in[];
out gl_PerVertex {
    vec4 gl_Position;
    float gl_ClipDistance[2];
};
layout(location = 0) out vec4 g_col;
void main() {
    for (int i = 0; i < 3; ++i) {
        for (int e = 0; e < 2; ++e) {
            int k = (i + e) % 3;
            gl_Position = gl_in[k].gl_Position;
            for (int j = 0; j < 2; ++j) gl_ClipDistance[j] = j == 0 ? gl_in[k].gl_ClipDistance[j] : -gl_in[k].gl_ClipDistance[j];
            g_col = vec4(i == 0, i == 1, i == 2, 1.0);
            EmitVertex();
        }
        EndPrimitive();
    }
}
