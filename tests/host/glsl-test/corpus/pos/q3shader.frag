uniform sampler2D u_diffuse;
uniform sampler2D u_lightmap;
uniform int u_alpha_func; // 0 none, 1 GT0, 2 LT128, 3 GE128
uniform vec4 u_rgbgen;
varying vec2 v_tc0;
varying vec2 v_tc1;
varying float v_fog;
void main() {
    vec4 c = texture2D(u_diffuse, v_tc0);
    if (u_alpha_func == 1) { if (c.a <= 0.0) discard; }
    else if (u_alpha_func == 2) { if (c.a >= 0.5) discard; }
    else if (u_alpha_func == 3) { if (c.a < 0.5) discard; }
    c.rgb *= texture2D(u_lightmap, v_tc1).rgb * u_rgbgen.rgb * 2.0;
    c *= gl_Color;
    gl_FragColor = vec4(mix(gl_Fog.color.rgb, c.rgb, v_fog), c.a);
}
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
