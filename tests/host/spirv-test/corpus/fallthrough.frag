// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#version 450
layout(location = 0) flat in ivec2 sel;
layout(location = 1) in vec4 val;
layout(location = 0) out vec4 o;
float f(int d) {
    float r = val.x;
    switch (d) { // the default block comes first in the module
    case 1: return 1.0;
    case 2: r += 2.0;
    default: return r;
    }
}
void main() {
    vec4 r = val;
    switch (sel.x) {
    case 3: r.x += 1.0;
    case 4: r.y += 1.0; if (r.y > 4.0) break;
    default: r.z += 1.0;
    case 5: switch (sel.y) { case 0: r.w += 1.0; default: r.w *= 2.0; case 7: break; } break;
    case 9: r = r.wzyx;
    }
    for (int i = 0; i < 4; ++i)
        switch (i ^ sel.y) { case 1: r.x += f(i); default: r.y += 1.0; continue; case 2: discard; }
    o = r * f(sel.y);
}
