// Uniform structs with nested arrays and sampler members
struct Layer { sampler2D tex; vec4 tint; float w[2]; };
struct Material { Layer layers[3]; mat3 uvm; int count; };
uniform Material mtl;
uniform sampler2D extra[2];
varying vec2 uv;
void main() {
    vec3 tuv = mtl.uvm * vec3(uv, 1.0);
    vec4 c = texture2D(mtl.layers[0].tex, tuv.xy) * mtl.layers[0].tint * mtl.layers[0].w[1];
    c += texture2D(mtl.layers[2].tex, uv) * mtl.layers[2].tint;
    if (mtl.count > 1) c += texture2D(extra[1], uv) + texture2D(extra[0], uv * 2.0);
    gl_FragColor = c;
}
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
