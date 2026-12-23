// EXPECT: initializer must be a constant expression
void main() { const float one = abs(-1.0); gl_FragColor = vec4(one); }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
