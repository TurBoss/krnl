// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#version 450
layout(vertices = 4) out;
layout(location = 0) in dvec3 a[];
layout(location = 2) in double s[][3];
layout(location = 0) out dvec3 oa[];
layout(location = 2) out dvec4 ob[][2];
layout(location = 6) patch out dvec3 op[2];
void main() {
    int i = gl_InvocationID, n = (i + 1) & 3;
    oa[gl_InvocationID] = a[n] + s[i][n % 3];
    ob[gl_InvocationID][i & 1] = dvec4(a[i], 0.0);
    ob[gl_InvocationID][i & 1][n] = 50.0lf;
    ob[gl_InvocationID][1 - (i & 1)] = dvec4(a[n][n % 3]);
    if (i == 2) op[1] = a[3].zyx, op[0].y = 8.5lf;
    gl_TessLevelOuter[0] = 1.0;
}
