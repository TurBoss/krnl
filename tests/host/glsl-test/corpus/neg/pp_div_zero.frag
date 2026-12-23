// EXPECT: division by zero in preprocessor expression
#if 1 / 0
#endif
void main() { gl_FragColor = vec4(1.0); }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
