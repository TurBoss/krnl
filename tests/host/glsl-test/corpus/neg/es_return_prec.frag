#version 100
// EXPECT: function redeclared with a different return precision
precision mediump float;
float three();
highp float three() { return 3.0; }
void main() { gl_FragColor = vec4(three()); }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
