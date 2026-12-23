// EXPECT: too many varyings
// LINKFAIL
varying vec4 v[33];
void main() { for (int i = 0; i < 33; ++i) v[i] = vec4(1.0); gl_Position = vec4(1.0); }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
