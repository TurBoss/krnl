// EXPECT: arrays cannot be out or inout parameters before GLSL 1.20
void f(out float x[2]) { x[0] = 1.0; }
void main() { gl_FragColor = vec4(0.0); }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
