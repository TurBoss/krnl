// EXPECT: 
struct S { float x; };
void main() { S s = S(1.0); gl_FragColor = vec4(s.y); }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
