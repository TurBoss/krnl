// EXPECT: implicitly sized array indexed with a non-constant expression
uniform int n;
void main() { gl_Position = gl_Vertex; for (int i = 0; i < n; i++) gl_TexCoord[i] = vec4(0.5); }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
