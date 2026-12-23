// EXPECT: implicitly sized array indexed with a non-constant expression
uniform int i;
float a[];
void main() { a[1] = 2.0; gl_FragColor = vec4(a[i]); }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
