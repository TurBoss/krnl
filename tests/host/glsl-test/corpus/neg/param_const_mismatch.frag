// EXPECT: function redeclared with different parameter qualifiers
void f(const in int i);
void main() { int i; f(i); gl_FragColor = vec4(0.0); }
void f(in int i) { i = 3; }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
