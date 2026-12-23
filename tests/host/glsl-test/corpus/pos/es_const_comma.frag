#version 100
// GLSL ES 1.00 section 5.10 does not exclude the sequence operator from constant expressions (ES 3.00 does)
precision mediump float;
const float f = (1.0, 2.0);
uniform float uf[(1, 2)];
float g = (f, 3.0);
void main() { gl_FragColor = vec4(f, g, uf[1], 1.0); }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
