#version 130
// EXPECT: sampler arrays must be indexed with constant expressions
uniform sampler2D s[2];
uniform int i;
out vec4 c;
void main() { c = texture(s[i], vec2(0.0)); }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
