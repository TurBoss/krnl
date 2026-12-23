// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#version 450
layout(location = 0) in vec4 tc;
layout(set = 0, binding = 0) uniform sampler1D t1;
layout(set = 0, binding = 1) uniform sampler2D t2;
layout(set = 0, binding = 2) uniform sampler3D t3;
layout(set = 0, binding = 3) uniform samplerCube tc_;
layout(set = 0, binding = 4) uniform sampler2DArray ta;
layout(set = 0, binding = 5) uniform sampler2DShadow ts;
layout(set = 0, binding = 6) uniform samplerCubeShadow tcs;
layout(set = 0, binding = 7) uniform isampler2D ti;
layout(set = 0, binding = 8) uniform usampler2D tu;
layout(set = 0, binding = 9) uniform sampler2DArrayShadow tas;
layout(set = 0, binding = 10) uniform samplerCubeArray tca;
layout(set = 1, binding = 0) uniform texture2D sep_img;
layout(set = 1, binding = 1) uniform sampler sep_smp;
layout(set = 0, binding = 11) uniform sampler1DArray t1a;
layout(location = 0) out vec4 o;
void main() {
    vec4 r = texture(t1, tc.x) + texture(t2, tc.xy, 0.5) + texture(t3, tc.xyz) + texture(tc_, tc.xyz);
    r += texture(ta, tc.xyz) + vec4(texture(ts, tc.xyz)) + texture(tcs, tc);
    r += vec4(texelFetch(ti, ivec2(tc.xy), 1)) + vec4(texelFetch(tu, ivec2(3, 4), 0));
    r += textureLod(t2, tc.xy, 2.0) + textureGrad(t2, tc.xy, dFdx(tc.xy), dFdy(tc.xy));
    r += textureProj(t2, tc.xyz) + textureProj(t2, tc) + textureProjLod(t2, tc.xyz, 1.0);
    r += textureOffset(t2, tc.xy, ivec2(1, -1)) + texelFetchOffset(t2, ivec2(tc.zw), 0, ivec2(2, 2));
    r += vec4(textureSize(t2, 0), textureSize(ta, 1).z, textureQueryLevels(t3));
    r += vec4(texture(tas, tc)) + texture(tca, tc) + texture(sampler2D(sep_img, sep_smp), tc.xy);
    r += texture(t1a, tc.xy) + vec4(textureSize(tc_, 0), textureSize(t1, 0), 0);
    r += textureProj(ts, tc) + textureLod(ts, tc.xyz, 0.0);
    o = r;
}
