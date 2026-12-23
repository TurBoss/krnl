// EXPECT: logical operator requires boolean scalars
void main() { bvec2 a = bvec2(true); bool b = a || a; gl_FragColor = vec4(float(b)); }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
