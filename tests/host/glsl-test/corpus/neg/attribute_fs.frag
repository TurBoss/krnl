// EXPECT: attributes are only allowed in vertex shaders
attribute vec4 a;
void main() { gl_FragColor = a; }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
