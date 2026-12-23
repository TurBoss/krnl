// EXPECT: no matching overload for call to built-in function 'dot'
void main() { gl_FragColor = vec4(dot(vec2(1.0), vec3(1.0))); }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
