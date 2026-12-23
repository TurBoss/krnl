// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#version 450
// A 5 pixel point in the colour of the opposite vertex at each vertex, adjacent ones included
layout(lines_adjacency) in;
layout(points, max_vertices = 4) out;
layout(location = 0) in vec4 v_col[4];
layout(location = 0) out vec4 g_col;
void main() {
    for (int i = 0; i < 4; ++i) {
        if (v_col[i].a == 0.0) continue;
        gl_Position = gl_in[i].gl_Position;
        gl_PointSize = 5.0;
        g_col = v_col[3 - i];
        EmitVertex();
    }
}
