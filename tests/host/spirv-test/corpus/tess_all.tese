// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#version 450
layout(quads, fractional_odd_spacing, cw, point_mode) in;
layout(location = 0) in vec4 b[];
struct S { vec2 p; float q[3]; };
layout(location = 1) in S s[][2];
layout(location = 16) patch in vec4 pv[4];
layout(location = 20) patch in Blk { float f; mat2 mm; vec3 arr[3]; } pb;
layout(push_constant) uniform P { int i, j; } pc;
layout(location = 0) out vec4 c;
in gl_PerVertex { vec4 gl_Position; float gl_PointSize; float gl_ClipDistance[3]; } gl_in[];
void main() {
    vec4 p = gl_in[0].gl_Position;
    for (int i = 0; i < gl_PatchVerticesIn; ++i) p += gl_in[i].gl_Position * gl_TessCoord.x;
    gl_Position = p + gl_in[pc.i].gl_ClipDistance[pc.j];
    gl_PointSize = gl_in[1].gl_PointSize;
    gl_ClipDistance[0] = gl_in[2].gl_ClipDistance[pc.j];
    c = pv[pc.i] + pv[0] + b[pc.i] * s[pc.i][pc.j].q[pc.i] + s[1][1].p.xyxy + pb.f + vec4(pb.mm[pc.i], pb.arr[pc.j].xz);
    c.x += gl_TessLevelOuter[pc.i] + gl_TessLevelInner[1] + gl_PrimitiveID;
    c.y += b[pc.i][pc.j];
}
