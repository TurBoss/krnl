// EXPECT: does not match function return type
#version 120
float f(int i) { return i; }
void main() { gl_Position = vec4(f(1)); }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
