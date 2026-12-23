// EXPECT: l-value swizzle contains duplicate components
void main() { vec4 v; v.xx = vec2(1.0); gl_FragColor = v; }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
