#version 120
invariant gl_Position;
varying vec4 v;
invariant v;
void main() { gl_Position = gl_Vertex; v = gl_Vertex; }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
