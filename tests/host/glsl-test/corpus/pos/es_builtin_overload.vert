#version 100
// GLSL ES 1.00 has no trunc() or modf(), and user code may overload the built-in functions it has
float trunc(float f) { return f; }
float modf(float f) { return f; }
float clamp(float x) { return x; }
float g(float x);
float g(float x) { return x; }
void main() { gl_Position = vec4(trunc(g(1.0)), modf(2.0), clamp(3.0), clamp(1.0, 0.0, 2.0)); }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
