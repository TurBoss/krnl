varying vec4 c;
uniform bool b;
void good(void) { c = vec4(0, 1, 0, 1); }
void bad(void) { c = vec4(1, 0, 0, 1); }
void main() { gl_Position = gl_Vertex; b ? good() : bad(); }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
