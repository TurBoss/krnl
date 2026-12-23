// EXPECT: too many vertex attributes
// LINKFAIL
attribute mat4 a0; attribute mat4 a1; attribute mat4 a2; attribute mat4 a3; attribute vec4 a4;
void main() { gl_Position = a0[0] + a1[1] + a2[2] + a3[3] + a4; }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
