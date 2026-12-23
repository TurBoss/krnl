// EXPECT: cannot be initialized
varying float v = 1.0;
void main() { gl_Position = vec4(v); }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
