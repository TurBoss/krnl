// GLSL 1.10/1.20 allow non-constant indices into sampler arrays (max-samplers loops over them)
uniform sampler2D s[3];
uniform int i;
void main() { gl_FragColor = texture2D(s[i], vec2(0.0)); }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
