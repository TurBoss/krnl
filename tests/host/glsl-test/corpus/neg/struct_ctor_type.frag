// EXPECT: structure constructor argument
struct S { float x; vec2 y; };
void main() { S s = S(1.0, 2.0); gl_FragColor = vec4(s.x); }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
