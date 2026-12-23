// EXPECT: cannot compare
void main() { bool b = vec2(1.0) == vec3(1.0); gl_FragColor = vec4(float(b)); }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
