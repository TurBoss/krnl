// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#version 450
layout(location = 0) in dvec3 a;
layout(location = 2) in dvec4 b;
layout(location = 4) in dmat2x3 m;
layout(location = 8) in dvec2 c;
layout(location = 9) in double d[2];
layout(location = 0) flat out dvec3 oa;
layout(location = 2) flat out double od;
layout(location = 2, component = 2) flat out double oe;
layout(location = 3) flat out dmat2x4 om;
layout(location = 7) flat out struct { dvec4 v; float f; double s; } os;
void main() { gl_Position = vec4(a, 1.0); oa = a.zyx; od = b.w; oe = d[1]; om = dmat2x4(dvec4(m[1], c.y), dvec4(m[0], c.x)); os.v = b; os.f = float(a.x); os.s = d[0]; }
