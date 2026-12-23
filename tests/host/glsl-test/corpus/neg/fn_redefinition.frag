// EXPECT: redefinition of function
float f(float x) { return x; }
float f(float y) { return y * 2.0; }
void main() { gl_FragColor = vec4(f(1.0)); }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
