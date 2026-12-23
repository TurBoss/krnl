#version 120
// Vertex-only built-ins: Lod lookups, ftransform, clip vertex, point size and fixed-function state
uniform sampler2D hm;
uniform samplerCube env;
uniform sampler1D ramp;
uniform sampler3D vol;
uniform sampler2DShadow shm;
varying vec4 v_misc;
void main() {
    vec4 h = texture2DLod(hm, gl_MultiTexCoord0.xy, 0.0) + texture2DProjLod(hm, gl_MultiTexCoord0.xyz, 1.0) +
             texture2DProjLod(hm, gl_MultiTexCoord0, 2.0) + textureCubeLod(env, gl_Normal, 0.0) +
             texture1DLod(ramp, gl_MultiTexCoord1.x, 0.0) + texture1DProjLod(ramp, gl_MultiTexCoord1.xy, 0.0) +
             texture1DProjLod(ramp, gl_MultiTexCoord1, 0.0) + texture3DLod(vol, gl_Vertex.xyz, 0.0) +
             texture3DProjLod(vol, gl_Vertex, 0.0) + shadow2DLod(shm, gl_Vertex.xyz, 0.0) +
             shadow2DProjLod(shm, gl_Vertex, 0.0) + texture2D(hm, gl_MultiTexCoord2.xy);
    vec4 p = gl_Vertex + vec4(gl_Normal * h.x, 0.0);
    gl_Position = ftransform();
    gl_ClipVertex = gl_ModelViewMatrix * p;
    gl_PointSize = clamp(gl_Point.size * inversesqrt(gl_Point.distanceQuadraticAttenuation),
                         gl_Point.sizeMin, gl_Point.sizeMax) + gl_Point.fadeThresholdSize +
                   gl_Point.distanceConstantAttenuation + gl_Point.distanceLinearAttenuation;
    gl_FrontColor = gl_Color * gl_LightModel.ambient + gl_FrontMaterial.emission + gl_BackMaterial.ambient;
    gl_BackColor = gl_SecondaryColor + gl_BackLightModelProduct.sceneColor + gl_BackLightProduct[1].diffuse;
    gl_FrontSecondaryColor = gl_TextureEnvColor[3] + gl_LightSource[7].halfVector + gl_LightSource[2].ambient;
    gl_BackSecondaryColor = vec4(gl_FogCoord, gl_NormalScale, gl_DepthRange.near + gl_DepthRange.far, gl_DepthRange.diff);
    gl_TexCoord[0] = vec4(dot(gl_EyePlaneS[0], p), dot(gl_EyePlaneT[0], p), dot(gl_EyePlaneR[1], p), dot(gl_EyePlaneQ[1], p));
    gl_TexCoord[1] = vec4(dot(gl_ObjectPlaneS[2], p), dot(gl_ObjectPlaneT[2], p), dot(gl_ObjectPlaneR[3], p), dot(gl_ObjectPlaneQ[3], p));
    gl_TexCoord[2] = gl_TextureMatrixInverseTranspose[1] * gl_MultiTexCoord3 + gl_TextureMatrixInverse[2] * gl_MultiTexCoord4 +
                     gl_TextureMatrixTranspose[3] * gl_MultiTexCoord5 + gl_MultiTexCoord6 + gl_MultiTexCoord7;
    gl_FogFragCoord = gl_Fog.density + gl_Fog.start + gl_Fog.end + gl_Fog.scale;
    v_misc = gl_ModelViewMatrixInverse * gl_ProjectionMatrixInverseTranspose * gl_ModelViewProjectionMatrixTranspose[0] +
             gl_ModelViewMatrixTranspose[1] + gl_ModelViewMatrixInverseTranspose[2] + gl_ProjectionMatrixInverse[3] +
             gl_ProjectionMatrixTranspose[0] + gl_ModelViewProjectionMatrixInverse[1] + gl_ProjectionMatrix[2] +
             gl_ModelViewProjectionMatrixInverseTranspose[3] + vec4(gl_MaxLights + gl_MaxClipPlanes + gl_MaxTextureUnits +
             gl_MaxTextureCoords + gl_MaxVertexAttribs + gl_MaxVertexUniformComponents + gl_MaxVaryingFloats +
             gl_MaxVertexTextureImageUnits + gl_MaxCombinedTextureImageUnits + gl_MaxTextureImageUnits +
             gl_MaxFragmentUniformComponents + gl_MaxDrawBuffers);
}
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
