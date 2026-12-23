// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#version 450
layout(vertices = 5) out;
layout(location = 0) in vec4 a[];
layout(location = 1) in mat3 m[];
struct S { vec2 p; float q[3]; };
layout(location = 0) out vec4 b[];
layout(location = 1) out S s[][2];
layout(location = 16) patch out vec4 pv[4];
layout(location = 20) patch out Blk { float f; mat2 mm; vec3 arr[3]; } pb;
layout(push_constant) uniform P { int i, j; } pc;
in gl_PerVertex { vec4 gl_Position; float gl_PointSize; } gl_in[];
out gl_PerVertex { vec4 gl_Position; float gl_PointSize; float gl_ClipDistance[2]; } gl_out[];
void main() {
    const int id = gl_InvocationID;
    gl_out[gl_InvocationID].gl_Position = gl_in[id % gl_PatchVerticesIn].gl_Position;
    gl_out[gl_InvocationID].gl_PointSize = gl_in[0].gl_PointSize + 1.0;
    gl_out[gl_InvocationID].gl_ClipDistance[1] = a[pc.i].x;
    gl_out[gl_InvocationID].gl_ClipDistance[pc.j & 1] = a[1][pc.j];
    b[gl_InvocationID] = a[gl_InvocationID] + vec4(m[pc.i][pc.j], gl_PrimitiveID);
    b[gl_InvocationID][pc.j] = 4.0;
    b[gl_InvocationID].zy = vec2(1, 2);
    s[gl_InvocationID][0].p = vec2(id);
    s[gl_InvocationID][pc.j].q[pc.i] = 3.0;
    s[gl_InvocationID][1].q = float[3](1., 2., 3.);
    barrier();
    memoryBarrier();
    vec4 sum = vec4(0);
    for (int i = 0; i < gl_out.length(); ++i) sum += b[i] + gl_out[i].gl_Position + s[i][pc.j].q[pc.i & 1] + b[i][pc.j];
    if (id == 0) {
        pv[pc.i] = sum;
        pv[1].yz = sum.xy;
        pb.mm[pc.i][1] = 2.0, pb.mm[0] = vec2(1);
        pb.arr[pc.i] = vec3(1), pb.arr[2][pc.j] = 1.0;
        pb.f = pv[pc.j].x + pb.arr[1].y;
        gl_TessLevelOuter[pc.i] = 3.0, gl_TessLevelOuter[3] = 1.0;
        gl_TessLevelInner[0] = 3.0, gl_TessLevelInner[1] = gl_TessLevelInner[0] + gl_TessLevelOuter[pc.j];
        for (int i = 0; i < 3; ++i) gl_TessLevelOuter[i] = 2.0;
    }
}
