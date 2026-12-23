#version 120
#if __VERSION__ != 120
#error version
#endif
#line 100
#if __LINE__ != 100
#error line directive
#endif
#line 7 3
#if __FILE__ != 3 || __LINE__ != 7
#error file directive
#endif
#define OP(a, b) a b
void main() { float x[2] = float[2](1.0, 2.0); gl_FragColor = vec4(OP(x[0], +) x[1]); }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
