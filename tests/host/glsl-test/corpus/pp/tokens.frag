// Numeric literal forms and operators that are adjacent tokens
void main() {
    int h = 0xFf + 0XA + 017 + 0;
    float f = 1.5e2 + .5 + 5. + 1e-1 + 2E+1 + 0.0;
    int x = h+++h; // h++ + h
    int y = x---x; // x-- - x
    gl_FragColor = vec4(float(h), f, float(x), float(y));
}
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
