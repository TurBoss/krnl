// EXPECT: array size must be greater than zero
#version 120
uniform vec4 [-1] a;
void main() { gl_Position = vec4(0.0); }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
