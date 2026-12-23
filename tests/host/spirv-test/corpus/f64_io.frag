// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#version 450
layout(location = 0) flat in dvec3 a[2];
layout(location = 4) flat in double d;
layout(location = 5) flat in int k;
layout(location = 0) out vec4 o;
void main() { o = vec4(a[k].z, a[1][k + 1], d, float(a[0].x < d)); }
