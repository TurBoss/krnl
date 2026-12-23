// EXPECT: array assignment requires GLSL 1.20
void main() { float a[2]; float b[2]; a[0] = 1.0; a[1] = 2.0; b = a; gl_FragColor = vec4(b[0]); }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
