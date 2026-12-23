// EXPECT: function definitions are not allowed inside functions
void main() {
    float foo(float x) { return x; }
    gl_FragColor = vec4(foo(0.5));
}
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
