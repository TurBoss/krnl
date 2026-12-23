// EXPECT: reserved keyword 'sampler2DRect'
#version 100
precision mediump float;
uniform sampler2DRect s;
void main() { gl_FragColor = vec4(1.0); }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
