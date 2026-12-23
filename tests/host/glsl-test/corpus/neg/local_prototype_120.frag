// EXPECT: function prototypes are only allowed at global scope
#version 120
void main() {
    float foo(float x);
    gl_FragColor = vec4(foo(0.5));
}
float foo(float x) { return x; }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
