// EXPECT: invalid swizzle
void main() { vec2 v = vec2(1.0); gl_FragColor = vec4(v.z); }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
