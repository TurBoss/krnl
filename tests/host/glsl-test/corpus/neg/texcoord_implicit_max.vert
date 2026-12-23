// EXPECT: index 8 out of range
void main() { gl_Position = gl_Vertex; gl_TexCoord[gl_MaxTextureCoords] = vec4(1.0); }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
