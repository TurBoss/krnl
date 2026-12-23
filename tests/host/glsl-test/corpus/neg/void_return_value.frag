// EXPECT: void function cannot return a value
void f() { return 1.0; }
void main() { f(); gl_FragColor = vec4(1.0); }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
