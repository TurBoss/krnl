// Quake3-style shader stage: tcMod scroll/rotate/turb, deformVertexes wave, fog
uniform float u_time;
uniform vec4 u_tcmod_scroll;   // xy scroll speed
uniform float u_tcmod_rotate;  // degrees per second
uniform vec4 u_turb;           // base, amplitude, phase, freq
uniform vec4 u_deform;         // base, amplitude, phase, freq
varying vec2 v_tc0;
varying vec2 v_tc1;
varying float v_fog;

float wave_sin(vec4 w) { return w.x + w.y * sin((w.z + u_time * w.w) * 6.2831853); }

void main() {
    vec4 pos = gl_Vertex;
    float div = (pos.x + pos.y + pos.z) * 0.01;
    pos.xyz += gl_Normal * wave_sin(vec4(u_deform.xy, u_deform.z + div, u_deform.w));
    vec2 tc = gl_MultiTexCoord0.st;
    tc += u_tcmod_scroll.xy * u_time;
    tc = fract(tc);
    float a = radians(u_tcmod_rotate * u_time);
    mat2 rot = mat2(cos(a), -sin(a), sin(a), cos(a));
    tc = rot * (tc - 0.5) + 0.5;
    float tp = (u_turb.z + u_time * u_turb.w) * 6.2831853;
    tc.s += sin((pos.x + pos.z) * 0.0078125 + tp) * u_turb.y;
    tc.t += sin(pos.y * 0.0078125 + tp) * u_turb.y;
    v_tc0 = tc;
    v_tc1 = gl_MultiTexCoord1.st;
    gl_Position = gl_ModelViewProjectionMatrix * pos;
    vec4 eye = gl_ModelViewMatrix * pos;
    gl_FogFragCoord = abs(eye.z);
    v_fog = clamp((gl_Fog.end - gl_FogFragCoord) * gl_Fog.scale, 0.0, 1.0);
    gl_FrontColor = gl_Color;
}
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
