// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#version 450
// Primitive and layer number in blue and alpha
layout(location = 0) in vec4 g_col;
layout(location = 0) out vec4 o_col;
void main() {
    o_col = vec4(g_col.rg, float(gl_PrimitiveID) / 255.0, float(gl_Layer * 10) / 255.0);
}
