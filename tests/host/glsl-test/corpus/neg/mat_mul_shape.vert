// EXPECT: incompatible operand shapes
#version 120
void main() { mat2x3 m = mat2x3(1.0); vec4 r = vec4(m * vec3(1.0), 1.0); gl_Position = r; }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
