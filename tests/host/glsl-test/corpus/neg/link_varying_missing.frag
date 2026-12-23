// EXPECT: fragment shader varying 'v_missing' is not declared in the vertex shader
// LINKFAIL
varying vec4 v_missing;
void main() { gl_FragColor = v_missing; }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
