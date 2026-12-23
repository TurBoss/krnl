// EXPECT: assignment to fragment shader varying
varying vec4 v;
void main() { v = vec4(1.0); gl_FragColor = v; }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
