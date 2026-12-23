// EXPECT: condition must be a boolean scalar
void main() { int i = 0; while (i) { i++; } gl_FragColor = vec4(1.0); }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
