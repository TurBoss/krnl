// EXPECT: too many samplers
// LINKFAIL
uniform sampler2D s[17];
void main() { gl_FragColor = texture2D(s[0], vec2(0.0)) + texture2D(s[16], vec2(0.0)); }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
