// EXPECT: no matching overload for call to 'f'
float f(vec2 v) { return v.x; }
void main() { gl_FragColor = vec4(f(1.0)); }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
