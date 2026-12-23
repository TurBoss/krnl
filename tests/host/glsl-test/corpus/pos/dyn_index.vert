// Dynamic indexing of uniform arrays, matrices, vectors, local arrays and output arrays
attribute vec4 a_bound_pos;
attribute vec4 a_weights;
attribute vec4 a_indices;
uniform mat4 bones[32];
uniform vec4 palette[16];
uniform int sel;
varying vec4 v_c;
varying vec4 gl_TexCoord[8];
void main() {
    vec4 p = vec4(0.0);
    for (int i = 0; i < 4; ++i) p += bones[int(a_indices[i])] * a_bound_pos * a_weights[i];
    vec4 loc[4];
    for (int i = 0; i < 4; ++i) loc[i] = palette[i * 2 + sel];
    mat4 m = bones[sel];
    vec4 col = m[sel] + loc[sel];
    col[sel] = p[sel];
    gl_TexCoord[sel] = col;
    v_c = col;
    gl_Position = p;
}
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
