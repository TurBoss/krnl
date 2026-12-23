// EXPECT: initializer must be a constant expression
uniform float u;
void main() { const float c = u; gl_FragColor = vec4(c); }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
