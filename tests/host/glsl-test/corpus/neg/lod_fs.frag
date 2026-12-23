// EXPECT: is only available in vertex shaders
uniform sampler2D s;
void main() { gl_FragColor = texture2DLod(s, vec2(0.0), 1.0); }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
