const float f = 1.0;
float f(float x) { return x * 2.0; }
float g() { return 0.5; }
const float g = 1.0;
void main() { gl_FragColor = vec4(f(f), g - g(), 0.0, 1.0); }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
