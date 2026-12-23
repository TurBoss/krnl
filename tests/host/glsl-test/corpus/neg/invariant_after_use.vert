// EXPECT: invariant declaration after a use
#version 120
void main() { gl_Position = gl_Vertex; }
invariant gl_Position;
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
