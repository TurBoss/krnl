// EXPECT: redefinition of 'x'
void main() { float x = 1.0; float x = 2.0; gl_FragColor = vec4(x); }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
