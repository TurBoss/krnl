// EXPECT: assignment requires an l-value
const float c = 1.0;
void main() { c = 2.0; gl_FragColor = vec4(c); }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
