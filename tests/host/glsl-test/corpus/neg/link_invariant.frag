// EXPECT: has mismatched invariant qualifiers
// LINKFAIL
#version 120
varying vec4 v;
void main() { gl_FragColor = v; }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
