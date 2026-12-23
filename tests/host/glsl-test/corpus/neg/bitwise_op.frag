// EXPECT: require GLSL 1.30
void main() { int a = 5 & 2; gl_FragColor = vec4(float(a)); }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
