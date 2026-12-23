// EXPECT: has a non-void return type but no return statement
vec4 foo(float x) { vec4 v; v.x = x; }
void main() { gl_Position = foo(2.0); }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
