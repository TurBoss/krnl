// EXPECT: 'invariant' requires GLSL 1.20
invariant gl_Position;
void main() { gl_Position = vec4(1.0); }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
