// EXPECT: embedded structure definitions require GLSL 1.10
#version 120
struct T { struct { float f; } s; };
void main() { gl_Position = vec4(1.0); }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
