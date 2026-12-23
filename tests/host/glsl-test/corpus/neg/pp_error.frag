// EXPECT: #error custom failure message X
#define X 42
#if X == 42
#error custom failure message X
#endif
void main() { gl_FragColor = vec4(1.0); }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
