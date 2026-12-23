#version 100
#ifdef GL_FRAGMENT_PRECISION_HIGH
precision highp float;
#else
precision mediump float;
#endif
uniform lowp sampler2D u_tex;
uniform mediump vec4 u_tint;
varying mediump vec2 v_uv0;
varying mediump vec2 v_uv1;
varying lowp float v_shade;
const int kTaps = 4;
void main() {
    mediump vec4 acc = vec4(0.0);
    for (int i = 0; i < kTaps; i++) {
        float f = float(i) / float(kTaps);
        acc += texture2D(u_tex, mix(v_uv0, v_uv1, f));
    }
    lowp vec4 c = acc / float(kTaps) * u_tint;
    gl_FragColor = vec4(c.rgb * v_shade, c.a);
}
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
