// EXPECT: invalid swizzle
void main() { vec4 v = vec4(1.0); gl_FragColor = vec4(v.xyzwx); }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
