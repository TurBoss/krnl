// EXPECT: 'discard' is only allowed in fragment shaders
void main() { gl_Position = vec4(1.0); discard; }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
