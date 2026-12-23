// EXPECT: array index must be an integer scalar
void main() { float a[2]; a[0] = 1.0; gl_FragColor = vec4(a[1.0]); }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
