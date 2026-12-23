// EXPECT: out of range
void main() { vec3 v = vec3(1.0); gl_FragColor = vec4(v[3]); }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
