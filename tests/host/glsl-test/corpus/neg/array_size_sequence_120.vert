// EXPECT: array size cannot use the sequence operator
#version 120
uniform float a[(5, 3)];
void main() { gl_Position = vec4(a[0]); }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
