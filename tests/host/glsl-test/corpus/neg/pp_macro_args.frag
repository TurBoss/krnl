// EXPECT: wrong number of macro arguments
#define F(a, b) a + b
void main() { gl_FragColor = vec4(F(1.0)); }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
