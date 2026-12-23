// EXPECT: recursive call to function
float f(float x) { return f(x); }
void main() { gl_Position = vec4(f(1.0)); }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
