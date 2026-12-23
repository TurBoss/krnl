// EXPECT: '?:' branches have different types
void main() { gl_FragColor = vec4(true ? 1.0 : vec2(1.0)); }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
