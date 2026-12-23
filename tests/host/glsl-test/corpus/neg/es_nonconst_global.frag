// EXPECT: global initializers must be constant expressions in GLSL ES
#version 100
precision mediump float;
uniform float u;
float g = u;
void main() { gl_FragColor = vec4(g); }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
