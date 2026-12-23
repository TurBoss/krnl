// Blinn-Phong with point/spot lights from gl_LightSource
varying vec3 v_normal;
varying vec3 v_eye;
uniform sampler2D diffuse_map;
uniform int num_lights;

vec4 light(int i, vec3 n, vec3 e) {
    vec3 L = gl_LightSource[i].position.xyz - e * gl_LightSource[i].position.w;
    float d = length(L);
    L /= d;
    float att = 1.0 / (gl_LightSource[i].constantAttenuation + gl_LightSource[i].linearAttenuation * d +
                       gl_LightSource[i].quadraticAttenuation * d * d);
    if (gl_LightSource[i].spotCutoff <= 90.0) {
        float sd = dot(-L, normalize(gl_LightSource[i].spotDirection));
        if (sd < gl_LightSource[i].spotCosCutoff) att = 0.0;
        else att *= pow(sd, gl_LightSource[i].spotExponent);
    }
    float ndl = max(dot(n, L), 0.0);
    vec4 c = gl_FrontLightProduct[i].ambient + gl_FrontLightProduct[i].diffuse * ndl;
    if (ndl > 0.0) {
        vec3 H = normalize(L - normalize(e));
        c += gl_FrontLightProduct[i].specular * pow(max(dot(n, H), 0.0), gl_FrontMaterial.shininess);
    }
    return c * att;
}

void main() {
    vec3 n = normalize(v_normal);
    if (!gl_FrontFacing) n = -n;
    vec4 c = gl_FrontLightModelProduct.sceneColor;
    for (int i = 0; i < 8; ++i) {
        if (i >= num_lights) break;
        c += light(i, n, v_eye);
    }
    gl_FragColor = c * texture2D(diffuse_map, gl_TexCoord[0].st) * gl_Color;
}
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
