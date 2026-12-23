// EXPECT: return type
float f() { return vec2(1.0); }
void main() { gl_FragColor = vec4(f()); }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
