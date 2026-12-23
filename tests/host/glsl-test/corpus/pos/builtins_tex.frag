#extension GL_ARB_texture_rectangle : enable
// Every fragment texture lookup variant including bias, projective, shadow and rectangle
uniform sampler1D s1;
uniform sampler2D s2;
uniform sampler3D s3;
uniform samplerCube sc;
uniform sampler1DShadow sh1;
uniform sampler2DShadow sh2;
uniform sampler2DRect sr;
uniform vec4 t;
uniform float bias;
void main() {
    vec4 c = texture1D(s1, t.x) + texture1D(s1, t.x, bias) + texture1DProj(s1, t.xy) + texture1DProj(s1, t, bias);
    c += texture2D(s2, t.xy) + texture2D(s2, t.xy, bias) + texture2DProj(s2, t.xyz) + texture2DProj(s2, t) +
         texture2DProj(s2, t.xyz, bias) + texture2DProj(s2, t, bias);
    c += texture3D(s3, t.xyz) + texture3D(s3, t.xyz, bias) + texture3DProj(s3, t) + texture3DProj(s3, t, bias);
    c += textureCube(sc, t.xyz) + textureCube(sc, t.xyz, bias);
    c += shadow1D(sh1, t.xyz) + shadow1D(sh1, t.xyz, bias) + shadow1DProj(sh1, t) + shadow1DProj(sh1, t, bias);
    c += shadow2D(sh2, t.xyz) + shadow2D(sh2, t.xyz, bias) + shadow2DProj(sh2, t) + shadow2DProj(sh2, t, bias);
    c += texture2DRect(sr, t.xy * 64.0) + texture2DRectProj(sr, t.xyz) + texture2DRectProj(sr, t);
    gl_FragColor = c;
}
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
