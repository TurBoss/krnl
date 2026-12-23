// EXPECT: syntax error
#extension GL_ARB_texture_rectangle: disable
uniform sampler2DRect s;
void main() { gl_FragColor = vec4(0.0); }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
