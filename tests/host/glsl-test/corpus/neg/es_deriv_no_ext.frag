// EXPECT: requires GL_OES_standard_derivatives
#version 100
precision mediump float;
void main() { gl_FragColor = vec4(dFdx(1.0)); }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
