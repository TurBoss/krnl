// EXPECT: assignment to uniform
uniform float u;
void main() { u = 1.0; gl_FragColor = vec4(u); }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
