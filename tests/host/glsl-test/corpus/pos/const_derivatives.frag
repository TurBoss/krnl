#version 120
void main() {
 const float dx = dFdx(0.0);
 const float fw = fwidth(0.0);
 if (dx == 0.0 && fw == 0.0) gl_FragColor = vec4(0.0, 1.0, 0.0, 1.0); else gl_FragColor = vec4(1.0, 0.0, 0.0, 1.0);
}
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
