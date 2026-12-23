// EXPECT: qualifiers are not allowed on structure members
struct S { const float x; };
void main() { gl_FragColor = vec4(1.0); }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
