// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#version 450
layout(location = 0) in Block { vec4 a; flat int id; noperspective vec2 np; vec3 arr[2]; } vi;
layout(location = 6) centroid in vec4 cen;
layout(location = 7) in float scal[3];
layout(set = 0, binding = 0) uniform sampler2D texs[4];
layout(set = 0, binding = 1) uniform UB { int which; } ub;
layout(location = 0) out vec4 o;
void kill_if(float v) { if (v < 0.0) discard; }
float pick(int i) { switch (uint(i) & 3u) { case 0u: return scal[0]; case 1u: return scal[1]; default: return scal[i % 3]; } }
void main() {
    kill_if(vi.a.w);
    vec4 c = texture(texs[1], vi.np) + texture(texs[ub.which], vi.a.xy);
    c.xyz += vi.arr[vi.id & 1] + vec3(pick(vi.id));
    o = c * cen;
    if (vi.id == 42) { o = vec4(1); return; }
    o.w = scal[vi.id % 3];
}
