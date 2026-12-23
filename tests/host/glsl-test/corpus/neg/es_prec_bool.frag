#version 100
// EXPECT: precision qualifiers only apply to floating-point, integer and sampler types
void main() { lowp bool b = true; gl_FragColor = vec4(b ? 1.0 : 0.0); }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
