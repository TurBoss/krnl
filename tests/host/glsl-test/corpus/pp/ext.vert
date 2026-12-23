#extension GL_ARB_texture_rectangle : require
#define USE_RECT 1
uniform sampler2DRect rect;
void main() {
#if USE_RECT
    gl_Position = texture2DRect(rect, gl_Vertex.xy);
#else
    gl_Position = undefined_symbol_in_skipped_code;
#endif
}
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
