// EXPECT: redefinition of
#version 120
float g() { return 0.5; }
const float g = 1.0;
void main() { gl_FragColor = vec4(g); }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
