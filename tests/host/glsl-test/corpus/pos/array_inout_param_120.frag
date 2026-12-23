#version 120
void f(inout float x[2]) { x[0] = 1.0; }
void main() { float a[2]; a[1] = 0.0; f(a); gl_FragColor = vec4(a[0]); }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
