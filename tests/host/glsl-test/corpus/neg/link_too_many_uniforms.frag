// EXPECT: too many uniforms
// LINKFAIL
uniform vec4 big[5000];
uniform int k;
void main() { gl_FragColor = big[k]; }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
