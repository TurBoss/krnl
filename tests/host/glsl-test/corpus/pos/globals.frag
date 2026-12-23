// Non-constant global initializers, global state across functions, out param into globals
uniform vec4 u;
vec4 g_acc = u * 2.0;
int g_calls;
void touch(out vec4 r) { g_calls++; r = g_acc; }
void main() {
    g_calls = 0;
    vec4 t;
    touch(t);
    touch(g_acc);
    gl_FragColor = t + g_acc + vec4(float(g_calls));
}
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
