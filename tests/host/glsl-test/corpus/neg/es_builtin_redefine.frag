// EXPECT: built-in functions cannot be redefined in GLSL ES
#version 100
precision mediump float;
float sin(float x) { return x; }
void main() { gl_FragColor = vec4(sin(1.0)); }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
