// EXPECT: macro names beginning with 'GL_' are reserved
#define GL_FOO 1
void main() { gl_FragColor = vec4(1.0); }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
