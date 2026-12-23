// EXPECT: arrays of arrays require GL_ARB_arrays_of_arrays
#version 120
void main() { float a[2][2]; gl_FragColor = vec4(1.0); }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
