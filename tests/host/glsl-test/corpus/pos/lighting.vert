// DUMP
// Per-pixel lighting: eye-space position and normal for the fragment shader
varying vec3 v_normal;
varying vec3 v_eye;
void main() {
    v_normal = normalize(gl_NormalMatrix * gl_Normal);
    v_eye = vec3(gl_ModelViewMatrix * gl_Vertex);
    gl_TexCoord[0] = gl_TextureMatrix[0] * gl_MultiTexCoord0;
    gl_FrontColor = gl_Color;
    gl_Position = ftransform();
}
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
