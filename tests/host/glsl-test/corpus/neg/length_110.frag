// EXPECT: array length() requires GLSL 1.20
void main() { float a[2]; gl_FragColor = vec4(float(a.length())); }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
