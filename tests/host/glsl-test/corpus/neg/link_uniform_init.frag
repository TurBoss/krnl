// EXPECT: initialized differently in the vertex and fragment shader
// LINKFAIL
#version 120
uniform float u = 2.0;
void main() { gl_FragColor = vec4(u); }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
