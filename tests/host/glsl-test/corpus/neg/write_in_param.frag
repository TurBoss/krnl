// EXPECT: assignment to read-only parameter
void f(const in float x) { x = 1.0; }
void main() { f(1.0); gl_FragColor = vec4(1.0); }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
