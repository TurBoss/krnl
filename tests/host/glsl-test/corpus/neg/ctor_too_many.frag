// EXPECT: too many arguments to constructor
void main() { vec2 v = vec2(1.0, 2.0, 3.0); gl_FragColor = vec4(v, 0.0, 0.0); }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
