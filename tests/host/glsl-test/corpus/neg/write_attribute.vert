// EXPECT: assignment to attribute
attribute vec4 a;
void main() { a = vec4(1.0); gl_Position = a; }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
