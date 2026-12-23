#version 120
int map[2048];
uniform int indexInArray;
void main() { int i = min(indexInArray, map.length() - 1); gl_FragColor = vec4(float(i)); }
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
