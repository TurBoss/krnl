// EXPECT: logical operator requires boolean scalars
void main() { bool b = 1 && true; gl_FragColor = vec4(float(b)); }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
