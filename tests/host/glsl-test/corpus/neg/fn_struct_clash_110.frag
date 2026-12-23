// EXPECT: redefinition of
vec4 foo(vec4 a) { return a; }
struct foo { float f; };
void main() { gl_FragColor = vec4(0.0); }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
