// EXPECT: recursive call to function
float a(float x);
float b(float x) { return a(x) + 1.0; }
float a(float x) { return x > 0.0 ? b(x - 1.0) : 0.0; }
void main() { gl_FragColor = vec4(a(3.0)); }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
