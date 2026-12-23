// EXPECT: relational operator requires matching int or float scalars
void main() { bool b = vec2(1.0) < vec2(2.0); gl_FragColor = vec4(float(b)); }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
