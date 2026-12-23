varying vec3 v_light;
varying vec3 v_half;
varying vec2 v_uv;
uniform sampler2D color_map;
uniform sampler2D normal_map;
uniform float gloss;
void main() {
    vec3 n = normalize(texture2D(normal_map, v_uv).rgb * 2.0 - 1.0);
    vec3 l = normalize(v_light);
    float diff = clamp(dot(n, l), 0.0, 1.0);
    float spec = pow(clamp(dot(n, normalize(v_half)), 0.0, 1.0), gloss);
    vec4 base = texture2D(color_map, v_uv);
    gl_FragColor = vec4(base.rgb * (diff + 0.1) + vec3(spec) * base.a, 1.0);
}
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
