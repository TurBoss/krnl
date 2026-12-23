// EXPECT: uniform initializers require GLSL 1.20
uniform float u = 1.0;
void main() { gl_FragColor = vec4(u); }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
