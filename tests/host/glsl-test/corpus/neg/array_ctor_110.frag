// EXPECT: array constructors require GLSL 1.20
void main() { float a[2] = float[2](1.0, 2.0); gl_FragColor = vec4(a[0]); }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
