// Scoping: shadowing, local structs, nested blocks, loop-scoped declarations, function scope
uniform float x;
float g = 1.0;
float shadow_param(float x) { float y = x * 2.0; { float x = y + 1.0; y = x; } return y + x; }
void main() {
    struct T { float v; };
    T t = T(x);
    float x = t.v + 1.0;      // shadows uniform
    for (int i = 0; i < 2; ++i) { float x = float(i); g += x; }
    {
        struct T { vec2 w; }; // shadows outer struct
        T u = T(vec2(x));
        g += u.w.y;
    }
    g = g + shadow_param(x);
    gl_FragColor = vec4(g, x, t.v, 0.0);
}
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
