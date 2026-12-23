// EXPECT: array must be sized
#version 100
precision mediump float;
void main() { float a[]; a[0] = 1.0; gl_FragColor = vec4(a[0]); }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
