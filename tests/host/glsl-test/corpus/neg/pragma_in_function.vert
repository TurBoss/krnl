// EXPECT: can only be used outside function definitions
void main() {
#pragma optimize(off)
  gl_Position = gl_Vertex;
}
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
