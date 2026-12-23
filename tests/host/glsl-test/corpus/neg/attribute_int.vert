// EXPECT: vertex shader inputs must be numeric
attribute int a;
void main() { gl_Position = vec4(float(a)); }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
