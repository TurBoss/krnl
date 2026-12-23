// EXPECT: invalid digit in octal constant
void main() { int i = 09; gl_FragColor = vec4(float(i)); }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
