// EXPECT: only in fragment shaders
uniform sampler2D s;
void main() { gl_Position = texture2D(s, vec2(0.0), 1.0); }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
