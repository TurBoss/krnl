// GLSL 1.30 / 1.40 constructs for the backends: each program runs both stages against the IR interpreter
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
// Inputs are random per lane; integer divisors (b & 7) - 3 include zero and negatives.

struct BackendCase {
    const char* name;
    const char* vs;
    const char* fs;
    bool exact;
};

#define NV_VS_FLAT "#version 130\nin vec4 p;\nflat out ivec4 a, b;\nflat out uvec4 ua, ub;\nout vec4 f;\n" \
                   "void main() { gl_Position = p; a = ivec4(p * 9.0); b = ivec4(p); ua = uvec4(abs(p) * 7.0); ub = uvec4(abs(p)); f = p; }\n"
#define NV_FS_INT "#version 130\nflat in ivec4 a, b;\nflat in uvec4 ua, ub;\nin vec4 f;\n"
#define NV_VS_TEX "#version 130\nin vec4 p;\nout vec4 t;\nflat out ivec4 i;\nvoid main() { gl_Position = p; t = p; i = ivec4(p * 5.0); }\n"
#define NV_FS_TEX "#version 130\nin vec4 t;\nflat in ivec4 i;\nout vec4 o;\n"
#define NV_VS_TEX140 "#version 140\nin vec4 p;\nout vec4 t;\nflat out ivec4 i;\nvoid main() { gl_Position = p; t = p; i = ivec4(p * 5.0); }\n"
#define NV_FS_TEX140 "#version 140\nin vec4 t;\nflat in ivec4 i;\nout vec4 o;\n"
#define NV_FS_SINK "#version 130\nout vec4 o;\nvoid main() { o = vec4(1.0); }\n"

static const BackendCase kBackendCases[] = {
    // integer and unsigned arithmetic
    {"idiv", NV_VS_FLAT, NV_FS_INT "out ivec4 o;\nvoid main() { ivec4 d = (b & 7) - 3; o = a / d + (a * 1000003) / (d | 1); }\n", true},
    {"imod", NV_VS_FLAT, NV_FS_INT "out ivec4 o;\nvoid main() { ivec4 d = (b & 7) - 3; o = (a * 7919) % (d | 1) + a % d; }\n", true},
    {"udiv", NV_VS_FLAT, NV_FS_INT "out uvec4 o;\nvoid main() { uvec4 d = ub & 3u; o = (ua * 2654435761u) / (d | 1u) + ua / d; }\n", true},
    {"umod", NV_VS_FLAT, NV_FS_INT "out uvec4 o;\nvoid main() { uvec4 d = ub & 3u; o = (ua * 2654435761u) % (d + 5u) + ua % d; }\n", true},
    {"idiv_const", NV_VS_FLAT, NV_FS_INT "out ivec4 o;\nvoid main() { o = a * 3001 / 7 + a / -3 + a % 5 + (a * 77) / 1024; }\n", true},
    {"udiv_const", NV_VS_FLAT, NV_FS_INT "out uvec4 o;\nvoid main() { o = ua * 40503u / 7u + ua % 10u + (ua * 3000017u) / 4096u; }\n", true},
    {"shifts", NV_VS_FLAT, NV_FS_INT "out ivec4 o;\nvoid main() { ivec4 s = b & 31; o = (a << s) ^ ((a * 99991) >> s) ^ ((a * -7) >> 3) ^ (a << 5); }\n", true},
    {"ushifts", NV_VS_FLAT, NV_FS_INT "out uvec4 o;\nvoid main() { uvec4 s = ub & 31u; o = ((ua * 2246822519u) >> s) + (ua << s) + ((ua * 3266489917u) >> 7u); }\n", true},
    {"bitwise", NV_VS_FLAT, NV_FS_INT "out ivec4 o;\nvoid main() { o = (a & b) | (~a ^ (b * 13)) | (a & 0x0ff0); }\n", true},
    {"imul", NV_VS_FLAT, NV_FS_INT "out ivec4 o;\nvoid main() { o = a * b * 65537 - a * 3 + -a; }\n", true},
    {"iminmax", NV_VS_FLAT, NV_FS_INT "out ivec4 o;\nvoid main() { o = clamp(a, -20, 20) + max(a, b * 3) + min(abs(a), 9) + sign(b); }\n", true},
    {"uminmax", NV_VS_FLAT, NV_FS_INT "out uvec4 o;\nvoid main() { o = clamp(ua, 3u, 11u) + max(ua, ub * 2u) + min(ua * 3000000000u, ub); }\n", true},
    {"icompare", NV_VS_FLAT, NV_FS_INT "out ivec4 o;\nvoid main() { o = ivec4(lessThan(a, b)) + 2 * ivec4(greaterThanEqual(ua * 2000000000u, ub)) + 4 * ivec4(equal(a & 3, b & 3)); }\n", true},
    {"int_vs", "#version 130\nin vec4 p;\nflat out ivec4 q;\nvoid main() { ivec4 a = ivec4(p * 1000.0); gl_Position = p; q = a / ((a & 7) - 3) + (a % 7) + (a >> 2) + (a << 3); }\n",
     "#version 130\nflat in ivec4 q;\nout ivec4 o;\nvoid main() { o = q; }\n", true},
    // conversions
    {"f2i_f2u", NV_VS_FLAT, NV_FS_INT "out ivec4 o;\nvoid main() { o = ivec4(f * 1000.7) + ivec4(uvec4(abs(f) * 3.0e9)) + ivec4(-f * 1.0e10); }\n", true},
    {"i2f_u2f", NV_VS_FLAT, NV_FS_INT "out vec4 o;\nvoid main() { o = vec4(a * 1000) + vec4(ua * 3000000000u) * 1.0e-6 + vec4(uvec4(a)); }\n", false},
    {"int_bool", NV_VS_FLAT, NV_FS_INT "out ivec4 o;\nvoid main() { bvec4 x = bvec4(a & 1); o = ivec4(x) + ivec4(bvec4(f)) * 2 + ivec4(uvec4(bvec4(ub))) * 4; }\n", true},
    {"round_trunc", NV_VS_FLAT, NV_FS_INT "out vec4 o;\nvoid main() { vec4 g = f * 7.3; o = round(g) + trunc(g) * 3.0 + roundEven(g) * 9.0; }\n", false},
    // switch
    {"switch", NV_VS_FLAT, NV_FS_INT "out ivec4 o;\nvoid main() { int r = 0;\n"
     "  for (int k = 0; k < 4; ++k) { switch ((a[k] & 7) - 2) { case -2: r += 1; case 0: r += 10; break; default: r += 100; case 3: r *= 2; continue; case 1: r -= 5; break; } r += 1000; }\n"
     "  switch (ua.x & 3u) { case 0u: r = -r; break; case 2u: r ^= 0x55; break; } o = ivec4(r); }\n", true},
    // interpolation qualifiers
    {"interp", "#version 130\nin vec4 p;\nflat out vec4 a;\nnoperspective out vec4 b;\ncentroid out vec4 c;\nnoperspective centroid out vec4 d;\nflat out int e;\n"
     "void main() { gl_Position = p; a = p * 2.0; b = p.yzwx; c = p.zwxy; d = -p; e = int(p.x * 8.0); }\n",
     "#version 130\nflat in vec4 a;\nnoperspective in vec4 b;\ncentroid in vec4 c;\nnoperspective centroid in vec4 d;\nflat in int e;\nout vec4 o;\n"
     "void main() { o = a + b * 3.0 + c * 5.0 + d * 7.0 + float(e); }\n", false},
    // system values and clip distances
    {"vertex_instance_id", "#version 140\nin vec4 p;\nflat out ivec2 q;\nvoid main() { gl_Position = p + float(gl_VertexID % 7); q = ivec2(gl_VertexID / 3, gl_InstanceID * 5 + gl_VertexID); }\n",
     "#version 140\nflat in ivec2 q;\nout ivec4 o;\nvoid main() { o = q.xyxy; }\n", true},
    {"clip_distance", "#version 130\nin vec4 p;\nout float gl_ClipDistance[6];\nvoid main() { gl_Position = p; for (int k = 0; k < 6; ++k) gl_ClipDistance[k] = dot(p, vec4(float(k) - 2.5)); }\n", NV_FS_SINK, false},
    {"clip_distance_dyn", "#version 130\nin vec4 p;\nin ivec4 n;\nout float gl_ClipDistance[8];\nvoid main() { gl_Position = p; for (int k = 0; k < 8; ++k) gl_ClipDistance[k] = 0.0; gl_ClipDistance[n.x & 7] = p.y; gl_ClipDistance[(n.y & 3) + 4] = p.z; }\n", NV_FS_SINK, false},
    // texelFetch on every target
    {"fetch_1d_2d_3d", NV_VS_TEX, NV_FS_TEX "uniform sampler1D s1;\nuniform sampler2D s2;\nuniform sampler3D s3;\n"
     "void main() { int l = i.w & 1; o = texelFetch(s1, i.x & 63, l) + texelFetch(s2, i.xy & 31, l) + texelFetch(s3, i.xyz & 3, 0); }\n", false},
    {"fetch_arrays", NV_VS_TEX, NV_FS_TEX "uniform sampler1DArray a1;\nuniform sampler2DArray a2;\n"
     "void main() { o = texelFetch(a1, ivec2(i.x & 63, i.y & 3), i.w & 1) + texelFetch(a2, ivec3(i.xy & 15, i.z & 3), 0); }\n", false},
    {"fetch_int", NV_VS_TEX, NV_FS_TEX "uniform isampler2D si;\nuniform usampler2DArray su;\nuniform isampler3D s3;\n"
     "void main() { o = vec4(texelFetch(si, i.xy & 15, 0)) + vec4(texelFetch(su, ivec3(i.xy & 7, i.z & 3), 1)) + vec4(texelFetch(s3, i.xyz & 3, 0)); }\n", false},
    {"fetch_offset", NV_VS_TEX, NV_FS_TEX "uniform sampler2D s2;\nuniform sampler2DArray a2;\nuniform sampler1D s1;\n"
     "void main() { o = texelFetchOffset(s2, i.xy & 15, 0, ivec2(-3, 2)) + texelFetchOffset(a2, ivec3(i.xy & 7, 1), 1, ivec2(1, -1)) + texelFetchOffset(s1, i.x & 15, 0, 5); }\n", false},
    {"fetch_rect_buffer", NV_VS_TEX140, NV_FS_TEX140 "uniform sampler2DRect r;\nuniform isampler2DRect ri;\nuniform samplerBuffer b;\nuniform usamplerBuffer ub;\n"
     "void main() { o = texelFetch(r, i.xy & 31) + vec4(texelFetch(ri, i.zw & 15)) + texelFetch(b, i.x & 255) + vec4(texelFetch(ub, i.y & 1023)); }\n", false},
    // textureSize on every target
    {"size_plain", NV_VS_TEX, NV_FS_TEX "uniform sampler1D s1;\nuniform sampler2D s2;\nuniform sampler3D s3;\nuniform samplerCube sc;\n"
     "void main() { int l = i.x & 3; o = vec4(textureSize(s1, l), textureSize(s2, l), 0) + vec4(textureSize(s3, l), 0) + vec4(textureSize(sc, l), 0, 0); }\n", false},
    {"size_arrays_shadow", NV_VS_TEX, NV_FS_TEX "uniform sampler1DArray a1;\nuniform sampler2DArray a2;\nuniform sampler1DShadow h1;\nuniform sampler2DShadow h2;\nuniform samplerCubeShadow hc;\nuniform sampler1DArrayShadow ha1;\nuniform sampler2DArrayShadow ha2;\n"
     "void main() { int l = i.y & 3; o = vec4(textureSize(a1, l), textureSize(h2, l)) + vec4(textureSize(a2, l), textureSize(h1, l)) + vec4(textureSize(hc, l), textureSize(ha1, l)) + vec4(textureSize(ha2, l), 0); }\n", false},
    {"size_int_rect_buffer", NV_VS_TEX140, NV_FS_TEX140 "uniform isampler2D si;\nuniform usampler3D su;\nuniform sampler2DRect r;\nuniform sampler2DRectShadow rs;\nuniform samplerBuffer b;\nuniform isamplerBuffer bi;\n"
     "void main() { o = vec4(textureSize(si, i.x & 1), textureSize(r)) + vec4(textureSize(su, 0), textureSize(b)) + vec4(textureSize(rs), textureSize(bi), 0); }\n", false},
    // explicit lod and gradients
    {"lod_all", NV_VS_TEX, NV_FS_TEX "uniform sampler1D s1;\nuniform sampler2D s2;\nuniform sampler3D s3;\nuniform samplerCube sc;\nuniform sampler1DArray a1;\nuniform sampler2DArray a2;\nuniform sampler1DShadow h1;\nuniform sampler2DShadow h2;\n"
     "void main() { float l = t.w * 2.0; o = textureLod(s1, t.x, l) + textureLod(s2, t.xy, l) + textureLod(s3, t.xyz, l) + textureLod(sc, t.xyz, l) + textureLod(a1, t.xy * 2.0, l) + textureLod(a2, t.xyz * 2.0, l) + vec4(textureLod(h1, t.xyz, l) + textureLod(h2, t.xyz, l)); }\n", false},
    {"grad_all", NV_VS_TEX, NV_FS_TEX "uniform sampler1D s1;\nuniform sampler2D s2;\nuniform sampler3D s3;\nuniform samplerCube sc;\nuniform sampler1DArray a1;\nuniform sampler2DArray a2;\n"
     "void main() { vec4 d = t * 0.1, e = t.wzyx * 0.05; o = textureGrad(s1, t.x, d.x, e.x) + textureGrad(s2, t.xy, d.xy, e.xy) + textureGrad(s3, t.xyz, d.xyz, e.xyz) + textureGrad(sc, t.xyz, d.xyz, e.xyz) + textureGrad(a1, t.xy * 2.0, d.x, e.x) + textureGrad(a2, t.xyz * 2.0, d.xy, e.xy); }\n", false},
    {"grad_shadow1d", NV_VS_TEX, NV_FS_TEX "uniform sampler1DShadow h1;\nvoid main() { o = vec4(textureGrad(h1, t.xyz, t.x * 0.1, t.w * 0.05)); }\n", false},
    {"grad_shadow2d", NV_VS_TEX, NV_FS_TEX "uniform sampler2DShadow h2;\nvoid main() { o = vec4(textureGrad(h2, t.xyz, t.xy * 0.1, t.wz * 0.05)); }\n", false},
    {"grad_shadowcube", NV_VS_TEX, NV_FS_TEX "uniform samplerCubeShadow hc;\nvoid main() { o = vec4(textureGrad(hc, t, t.xyz * 0.1, t.wzy * 0.05)); }\n", false},
    {"grad_shadow1darray", NV_VS_TEX, NV_FS_TEX "uniform sampler1DArrayShadow ha1;\nvoid main() { o = vec4(textureGrad(ha1, t.xyz, t.x * 0.1, t.w * 0.05)); }\n", false},
    {"grad_shadow2darray", NV_VS_TEX, NV_FS_TEX "uniform sampler2DArrayShadow ha2;\nvoid main() { o = vec4(textureGrad(ha2, t, t.xy * 0.1, t.wz * 0.05)); }\n", false},
    {"grad_zero", NV_VS_TEX, NV_FS_TEX "uniform sampler2DShadow h2;\nuniform sampler3D s3;\nuniform samplerCube sc;\nuniform sampler2DArray a2;\n"
     "void main() { o = vec4(textureGrad(h2, vec3(t.xy, 0.0), vec2(0.0), vec2(0.0))) + textureGrad(s3, t.xyz, vec3(0.0), vec3(0.0)) + textureGrad(sc, t.xyz, vec3(0.0), vec3(0.0)) + textureGrad(a2, vec3(t.xy, 0.0), vec2(0.0), vec2(0.0)); }\n", false},
    {"grad_rect", NV_VS_TEX140, NV_FS_TEX140 "uniform sampler2DRect r;\nvoid main() { o = textureGrad(r, t.xy * 32.0, t.xy * 2.0, t.wz) + texture(r, t.xy * 16.0); }\n", false},
    {"grad_rectshadow", NV_VS_TEX140, NV_FS_TEX140 "uniform sampler2DRectShadow rs;\nvoid main() { o = vec4(textureGrad(rs, vec3(t.xy * 32.0, t.z), t.xy * 2.0, t.wz) + texture(rs, vec3(t.xy * 8.0, t.w))); }\n", false},
    // offsets, bias and integer samplers
    {"offsets", NV_VS_TEX, NV_FS_TEX "uniform sampler2D s2;\nuniform sampler3D s3;\nuniform sampler2DArray a2;\nuniform sampler2DShadow h2;\nuniform sampler1DArray a1;\n"
     "void main() { o = textureOffset(s2, t.xy, ivec2(-8, 7)) + textureOffset(s3, t.xyz, ivec3(1, -2, 3), t.w) + textureOffset(a2, t.xyz, ivec2(2, 2)) + vec4(textureOffset(h2, t.xyz, ivec2(-1, 1))) + textureLodOffset(a1, t.xy, t.w, -4) + textureGradOffset(s2, t.xy, t.zw * 0.1, t.wz * 0.1, ivec2(3, -3)); }\n", false},
    {"offset_targets", NV_VS_TEX, NV_FS_TEX "uniform sampler1D s1;\nuniform sampler1DArray a1;\nuniform sampler1DShadow h1;\nuniform sampler1DArrayShadow ha1;\nuniform sampler2DArray a2;\nuniform sampler3D s3;\n"
     "void main() { o = textureOffset(s1, t.x, -8) + textureOffset(a1, t.xy, 7) + vec4(textureOffset(h1, t.xyz, 3) + textureOffset(ha1, t.xyz, -2)) + textureOffset(a2, t.xyz, ivec2(-8, 7), t.w) + textureOffset(s3, t.xyz, ivec3(7, -8, 1)); }\n", false},
    {"offset_array_shadow", NV_VS_TEX, NV_FS_TEX "uniform sampler2DArrayShadow ha2;\nvoid main() { o = vec4(textureOffset(ha2, t, ivec2(-8, 7))); }\n", false},
    {"offset_lod_grad", NV_VS_TEX, NV_FS_TEX "uniform sampler3D s3;\nuniform sampler2DArray a2;\nuniform sampler2DShadow h2;\nuniform sampler2DArrayShadow ha2;\nuniform sampler1D s1;\n"
     "void main() { vec4 d = t * 0.1, e = t.wzyx * 0.05; o = textureLodOffset(s3, t.xyz, t.w, ivec3(-1, 2, -3)) + textureGradOffset(a2, t.xyz, d.xy, e.xy, ivec2(5, -6)) + textureGradOffset(s3, t.xyz, d.xyz, e.xyz, ivec3(1, 1, -1)) + vec4(textureGradOffset(h2, t.xyz, d.xy, e.xy, ivec2(-4, 4)) + textureGradOffset(ha2, t, d.xy, e.xy, ivec2(2, -7))) + textureGradOffset(s1, t.x, d.x, e.x, 6); }\n", false},
    {"offset_proj_bias", NV_VS_TEX, NV_FS_TEX "uniform sampler2D s2;\nuniform sampler3D s3;\nuniform sampler2DShadow h2;\nuniform sampler1D s1;\n"
     "void main() { o = textureProjOffset(s2, t.xyw, ivec2(3, -2)) + textureProjOffset(s3, t, ivec3(-1, 0, 2), t.z) + vec4(textureProjOffset(h2, t, ivec2(1, 1))) + textureProjLodOffset(s1, t.xy, t.z, -5) + textureProjGradOffset(s2, t, t.xy * 0.1, t.yx * 0.1, ivec2(0, 7)) + textureOffset(s2, t.xy, ivec2(-3, 4), t.w); }\n", false},
    {"offset_fetch", NV_VS_TEX140, NV_FS_TEX140 "uniform sampler1D s1;\nuniform sampler3D s3;\nuniform sampler1DArray a1;\nuniform isampler2DArray a2;\nuniform sampler2DRect r;\nuniform usampler2D u2;\n"
     "void main() { o = texelFetchOffset(s1, i.x & 15, 0, -8) + texelFetchOffset(s3, i.xyz & 3, 0, ivec3(1, -1, 7)) + texelFetchOffset(a1, ivec2(i.x & 15, i.y & 3), 1, 3) + vec4(texelFetchOffset(a2, ivec3(i.xy & 7, i.z & 3), 0, ivec2(-2, 5))) + texelFetchOffset(r, i.xy & 15, ivec2(4, -4)) + vec4(texelFetchOffset(u2, i.zw & 7, 1, ivec2(7, 7))); }\n", false},
    {"offset_rect_int", NV_VS_TEX140, NV_FS_TEX140 "uniform sampler2DRect r;\nuniform sampler2DRectShadow rs;\nuniform isampler2D si;\nuniform usampler2DArray ua;\n"
     "void main() { o = textureOffset(r, t.xy * 32.0, ivec2(-8, 3)) + vec4(textureOffset(rs, vec3(t.xy * 32.0, t.z), ivec2(2, -1))) + textureGradOffset(r, t.xy * 9.0, t.xy, t.wz, ivec2(1, 6)) + vec4(textureOffset(si, t.xy, ivec2(-7, 7))) + vec4(textureLodOffset(ua, t.xyz, t.w, ivec2(3, 3))); }\n", false},
    {"offset_vs", "#version 130\nin vec4 p;\nuniform sampler2D s2;\nuniform sampler3D s3;\nuniform isampler1D i1;\nout vec4 c;\n"
     "void main() { gl_Position = p; c = textureOffset(s2, p.xy, ivec2(-8, 7)) + textureLodOffset(s3, p.xyz, p.w, ivec3(1, 2, 3)) + vec4(texelFetchOffset(i1, int(p.x * 9.0) & 15, 0, -3)) + textureGradOffset(s2, p.zw, p.xy, p.yx, ivec2(4, -5)); }\n",
     "#version 130\nin vec4 c;\nout vec4 o;\nvoid main() { o = c; }\n", false},
    {"vs_grad_cube", "#version 140\nin vec4 p;\nuniform samplerCube s;\nout vec4 c;\n"
     "void main() { vec4 d = p * 0.1, e = p.wzyx * 0.07; gl_Position = p; c = textureGrad(s, p.xyz, d.xyz, e.xyz); }\n",
     "#version 140\nin vec4 c;\nout vec4 o;\nvoid main() { o = c; }\n", false},
    {"vs_grad_3d", "#version 140\nin vec4 p;\nuniform sampler3D s;\nout vec4 c;\n"
     "void main() { vec4 d = p * 0.1, e = p.wzyx * 0.07; gl_Position = p; c = textureGrad(s, p.xyz, d.xyz, e.xyz); }\n",
     "#version 140\nin vec4 c;\nout vec4 o;\nvoid main() { o = c; }\n", false},
    {"vs_grad_shadow2d", "#version 140\nin vec4 p;\nuniform sampler2DShadow s;\nout vec4 c;\n"
     "void main() { vec4 d = p * 0.1, e = p.wzyx * 0.07; gl_Position = p; c = vec4(textureGrad(s, p.xyz, d.xy, e.xy)); }\n",
     "#version 140\nin vec4 c;\nout vec4 o;\nvoid main() { o = c; }\n", false},
    {"vs_grad_1darray", "#version 140\nin vec4 p;\nuniform sampler1DArray s;\nout vec4 c;\n"
     "void main() { vec4 d = p * 0.1, e = p.wzyx * 0.07; gl_Position = p; c = textureGrad(s, p.xy, d.x, e.x); }\n",
     "#version 140\nin vec4 c;\nout vec4 o;\nvoid main() { o = c; }\n", false},
    {"vs_grad_rect", "#version 140\nin vec4 p;\nuniform sampler2DRect s;\nout vec4 c;\n"
     "void main() { vec4 d = p * 0.1, e = p.wzyx * 0.07; gl_Position = p; c = textureGrad(s, p.xy * 9.0, d.xy * 4.0, e.xy); }\n",
     "#version 140\nin vec4 c;\nout vec4 o;\nvoid main() { o = c; }\n", false},
    {"vs_grad_2darray", "#version 140\nin vec4 p;\nuniform sampler2DArray s;\nout vec4 c;\n"
     "void main() { vec4 d = p * 0.1, e = p.wzyx * 0.07; gl_Position = p; c = textureGrad(s, p.xyz, vec2(0.0), e.xy); }\n",
     "#version 140\nin vec4 c;\nout vec4 o;\nvoid main() { o = c; }\n", false},
    {"vs_grad_2d", "#version 140\nin vec4 p;\nuniform sampler2D s;\nout vec4 c;\n"
     "void main() { vec4 d = p * 0.1, e = p.wzyx * 0.07; gl_Position = p; c = textureGrad(s, p.xy, d.xy, e.xy); }\n",
     "#version 140\nin vec4 c;\nout vec4 o;\nvoid main() { o = c; }\n", false},
    {"bias_proj", NV_VS_TEX, NV_FS_TEX "uniform sampler2D s2;\nuniform samplerCube sc;\nuniform sampler2DShadow h2;\nuniform sampler3D s3;\n"
     "void main() { o = texture(s2, t.xy, t.w) + texture(sc, t.xyz, t.x) + textureProj(s3, t, t.y) + vec4(textureProj(h2, t)) + textureProjLod(s2, t.xyw, t.z) + textureProjGrad(s2, t, t.xy * 0.1, t.yx * 0.1); }\n", false},
    {"int_samplers", NV_VS_TEX, NV_FS_TEX "uniform isampler2D si;\nuniform usamplerCube uc;\nuniform isampler2DArray ia;\nuniform usampler1D u1;\n"
     "void main() { o = vec4(texture(si, t.xy)) + vec4(texture(uc, t.xyz)) + vec4(textureLod(ia, t.xyz, t.w)) + vec4(textureGrad(u1, t.x, t.y * 0.1, t.z * 0.1)) + vec4(textureOffset(si, t.xy, ivec2(1))); }\n", false},
    {"vs_textures", "#version 130\nin vec4 p;\nuniform sampler2D s2;\nuniform isampler2DArray ia;\nout vec4 c;\n"
     "void main() { gl_Position = p; c = textureLod(s2, p.xy, p.z) + vec4(texelFetch(ia, ivec3(p.xyz * 9.0) & 7, 0)) + vec4(textureSize(s2, 1), 0, 0) + texture(s2, p.zw); }\n",
     "#version 130\nin vec4 c;\nout vec4 o;\nvoid main() { o = c; }\n", false},
    // uniform blocks
    {"ublock", "#version 140\nin vec4 p;\nuniform B { vec4 v[6]; mat4 m; ivec4 n; float s; };\nlayout(row_major) uniform R { mat3x4 rm; vec2 w; };\nflat out ivec4 q;\nout vec4 c;\n"
     "void main() { int k = int(abs(p.x) * 5.0); gl_Position = m * p + v[k] + rm * p.xyz; c = v[(k + 2) % 6] * s + vec4(w, 0, 1); q = n + ivec4(k); }\n",
     "#version 140\nuniform B { vec4 v[6]; mat4 m; ivec4 n; float s; };\nuniform U2 { vec4 x[3]; } ub[2];\nflat in ivec4 q;\nin vec4 c;\nout vec4 o;\n"
     "void main() { int k = q.x & 1; o = c * v[q.y & 3] + m[q.z & 3] + float(n.w) + ub[0].x[k] + ub[1].x[(q.w & 1) + 1]; }\n", false},
    {"uniform_dyn", "#version 130\nin vec4 p;\nuniform vec4 u[16];\nuniform ivec2 iu[4];\nflat out ivec4 q;\n"
     "void main() { int k = int(abs(p.x) * 7.0); gl_Position = u[k] + u[15 - k] * p; q = ivec4(iu[k & 3], iu[(k + 1) & 3]); }\n",
     "#version 130\nflat in ivec4 q;\nout ivec4 o;\nuniform uvec4 uu[8];\nvoid main() { o = q + ivec4(uu[q.x & 7]); }\n", true},
};

inline void run_backend_cases() {
    for (const BackendCase& c : kBackendCases) {
        Options o;
        o.max_version = 140, o.tex_offsets = native_offsets;
        Shader a, b;
        Program p;
        if (!compile(Stage::kVertex, c.vs, std::strlen(c.vs), o, a)) {
            std::printf("FAIL %s: vertex shader does not compile: %s\n", c.name, L(a.log));
            ++mismatches;
            continue;
        }
        if (!compile(Stage::kFragment, c.fs, std::strlen(c.fs), o, b)) {
            std::printf("FAIL %s: fragment shader does not compile: %s\n", c.name, L(b.log));
            ++mismatches;
            continue;
        }
        AttribBinding binds[] = {{"p", 0}, {"n", 1}};
        if (!link(a, b, binds, 2, p)) {
            std::printf("FAIL %s: link: %s\n", c.name, L(p.log));
            ++mismatches;
            continue;
        }
        std::vector<uint32_t> cb[2];
        for (int s = 0; s < 2; ++s) { // default uniforms: distinct small values, integers where the cases index with them
            cb[s].assign(p.defaults[s].data(), p.defaults[s].data() + p.defaults[s].size());
            for (const Uniform& u : p.uniforms)
                if (u.offset[s] != kNoSlot && u.sampler == kNoSlot && !u.builtin && u.block == kNoSlot)
                    for (uint32_t w = 0; w < u.array * u.cols * 4u && u.offset[s] + w < cb[s].size(); ++w) {
                        const bool is_int = u.type == GlType::kInt || u.type == GlType::kUint ||
                                            (u.type >= GlType::kIVec2 && u.type <= GlType::kIVec4) || (u.type >= GlType::kUVec2 && u.type <= GlType::kUVec4);
                        cb[s][u.offset[s] + w] = is_int ? w * 7u + 1u : fb(0.25f * float(w) - 1.5f);
                    }
        }
        run_program(std::string(native_offsets ? "nv_no_" : "nv_") + c.name, p, cb, c.exact);
    }
}
