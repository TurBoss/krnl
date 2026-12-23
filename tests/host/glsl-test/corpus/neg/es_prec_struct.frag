#version 100
// EXPECT: precision qualifiers only apply to floating-point, integer and sampler types
lowp struct S { lowp float a; };
void main() { gl_FragColor = vec4(0.0); }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
