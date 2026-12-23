// EXPECT: identifiers starting with 'gl_' are reserved
void main() { float gl_x = 1.0; gl_FragColor = vec4(gl_x); }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
