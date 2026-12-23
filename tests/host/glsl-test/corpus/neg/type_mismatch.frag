// EXPECT: cannot initialize variable of type
void main() { vec3 v = vec4(1.0); gl_FragColor = vec4(v, 1.0); }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
