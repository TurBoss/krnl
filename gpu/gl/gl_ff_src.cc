// OpenGL fixed-function programs: the GLSL source of an FfKey, without context state (driver rigs link it too)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "gl/gl_glsl_int.h"

namespace glint {

void sb_add(Vec<char>& b, const char* s) {
    size_t n = 0;
    while (s[n]) ++n;
    b.append(s, n);
}
void sb_add_u(Vec<char>& b, uint32_t v) {
    char tmp[12];
    size_t n = 0;
    do { tmp[n++] = static_cast<char>('0' + (v % 10u)); v /= 10u; } while (v);
    while (n--) b.push(tmp[n]);
}

// Texture environment of unit u applied to the previous colour c (GL 2.1 tables 3.22, 3.24, 3.25)
void ff_tex_env(Vec<char>& fs, const FfKey& key, uint32_t u) {
    const FfUnitKey& f = key.unit[u];
    auto add = [&](const char* a) { sb_add(fs, a); };
    auto addn = [&](const char* a, const char* b) { sb_add(fs, a), sb_add_u(fs, u), sb_add(fs, b); };
    const GLenum b = f.base;
    const bool has_c = b != GL_ALPHA, has_a = b != GL_LUMINANCE && b != GL_RGB;
    addn("  { vec4 t = t", ";\n");
    switch (f.mode) {
    case GL_REPLACE:
        if (has_c) add("    c.rgb = t.rgb;\n");
        if (has_a) add("    c.a = t.a;\n");
        break;
    case GL_DECAL:
        if (b == GL_RGB) add("    c.rgb = t.rgb;\n");
        else if (b == GL_RGBA) add("    c.rgb = mix(c.rgb, t.rgb, t.a);\n");
        break;
    case GL_BLEND:
        if (has_c) addn("    c.rgb = mix(c.rgb, gl_TextureEnvColor[", "].rgb, t.rgb);\n");
        if (b == GL_INTENSITY) addn("    c.a = mix(c.a, gl_TextureEnvColor[", "].a, t.a);\n");
        else if (has_a) add("    c.a *= t.a;\n");
        break;
    case GL_ADD:
        if (has_c) add("    c.rgb += t.rgb;\n");
        if (b == GL_INTENSITY) add("    c.a += t.a;\n");
        else if (has_a) add("    c.a *= t.a;\n");
        break;
    case GL_COMBINE: {
        auto src = [&](GLenum e) {
            if (e >= GL_TEXTURE0 && key.on(e - GL_TEXTURE0)) {
                fs.push('t'), sb_add_u(fs, e - GL_TEXTURE0);
            } else if (e == GL_CONSTANT) {
                addn("gl_TextureEnvColor[", "]");
            } else if (e == GL_PRIMARY_COLOR) {
                add("gl_Color");
            } else if (e == GL_PREVIOUS) {
                add("p");
            } else {
                add("t");
            }
        };
        auto arg = [&](uint32_t i, bool alpha) {
            const GLenum op = alpha ? f.op_a[i] : f.op_rgb[i];
            const bool inv = op == GL_ONE_MINUS_SRC_COLOR || op == GL_ONE_MINUS_SRC_ALPHA;
            add(inv ? "(1.0 - " : "(");
            src(alpha ? f.src_a[i] : f.src_rgb[i]);
            add(alpha || op == GL_SRC_ALPHA || op == GL_ONE_MINUS_SRC_ALPHA ? ".a" : ".rgb");
            add(")");
        };
        auto func = [&](GLenum fn, bool alpha) {
            switch (fn) {
            case GL_REPLACE: arg(0, alpha); break;
            case GL_ADD: arg(0, alpha), add(" + "), arg(1, alpha); break;
            case GL_ADD_SIGNED: arg(0, alpha), add(" + "), arg(1, alpha), add(" - 0.5"); break;
            case GL_INTERPOLATE:
                arg(0, alpha), add(" * "), arg(2, alpha), add(" + "), arg(1, alpha), add(" * (1.0 - "), arg(2, alpha);
                add(")");
                break;
            case GL_SUBTRACT: arg(0, alpha), add(" - "), arg(1, alpha); break;
            case GL_DOT3_RGB: case GL_DOT3_RGBA:
                // an alpha operand stands for all three channels (GL 2.1 table 3.24)
                add("4.0 * dot(vec3("), arg(0, false), add(") - 0.5, vec3("), arg(1, false), add(") - 0.5)");
                break;
            default: arg(0, alpha), add(" * "), arg(1, alpha); break;
            }
        };
        const bool dot4 = f.comb_rgb == GL_DOT3_RGBA;
        add("    vec4 p = c;\n    c.rgb = vec3(");
        func(f.comb_rgb, false);
        add(");\n    c.a = ");
        if (dot4) add("c.r");
        else func(f.comb_a, true);
        add(";\n");
        if (f.rgb_scale != 1.0f) add(f.rgb_scale == 2.0f ? "    c.rgb *= 2.0;\n" : "    c.rgb *= 4.0;\n");
        // ALPHA_SCALE applies to the dot product in alpha too (GL 2.1 section 3.8.13)
        if (f.a_scale != 1.0f) add(f.a_scale == 2.0f ? "    c.a *= 2.0;\n" : "    c.a *= 4.0;\n");
        break;
    }
    default: // GL_MODULATE
        if (has_c) add("    c.rgb *= t.rgb;\n");
        if (has_a) add("    c.a *= t.a;\n");
        break;
    }
    add(key.state & kFfNoClamp ? "  }\n" : "    c = clamp(c, 0.0, 1.0);\n  }\n");
}

void build_ff_sources(const FfKey& fk, Vec<char>& vs, Vec<char>& fs) {
    const uint64_t key = fk.state;
    const uint32_t af = (key >> kFfAlphaShift) & 7u;
    const uint32_t fm = (key >> kFfFogShift) & 3u;
    const bool lit = (key & kFfLighting) != 0u;
    const uint32_t lm = (key >> 14) & 0xFFu;
    const bool cm = ((key >> 22) & 1u) != 0u;
    const bool nrm = ((key >> 23) & 1u) != 0u;
    const bool csum = (key & kFfColorSum) != 0u;
    const uint32_t clip = (key >> 25) & 0x3Fu;
    const bool sum = ((key >> 31) & 1u) != 0u;
    const bool fog_coord = (key & kFfFogCoord) != 0u; // GL_FOG_COORD_SRC is GL_FOG_COORD
    const bool two_side = ((key >> 32) & 1u) != 0u, local = ((key >> 33) & 1u) != 0u, sep = ((key >> 34) & 1u) != 0u;
    const uint32_t cm_bits = static_cast<uint32_t>(key >> 35) & 0xfu, cm_faces = static_cast<uint32_t>(key >> 39) & 3u;
    const uint32_t pix = static_cast<uint32_t>(key >> 48) & 3u;
    const bool attenuate = (key >> 44 & 1u) != 0u, noclamp = (key & kFfNoClamp) != 0u;

    // --- Vertex shader ---
    if (pix) {
        // Window-space image quad; texture coordinates and fog distance of the raster position (GL 2.1 3.6.5)
        sb_add(vs, "attribute vec4 pos;\nattribute vec2 tc;\nvarying vec2 pix_tc;\nuniform float ff_pix_fog;\n");
        for (uint32_t u = 0; u < fk.units(); ++u)
            if (fk.unit[u].mode) sb_add(vs, "uniform vec4 ff_pix_tc"), sb_add_u(vs, u), sb_add(vs, ";\n");
        sb_add(vs, "void main() {\n  gl_Position = pos;\n  pix_tc = tc;\n");
        for (uint32_t u = 0; u < fk.units(); ++u) {
            if (!fk.unit[u].mode) continue;
            sb_add(vs, "  gl_TexCoord["), sb_add_u(vs, u), sb_add(vs, "] = ff_pix_tc"), sb_add_u(vs, u), sb_add(vs, ";\n");
        }
        if (fm != 0u) sb_add(vs, "  gl_FogFragCoord = ff_pix_fog;\n");
        sb_add(vs, "}\n");
    } else {
        for (uint32_t s = 0; s < kPvmSlots; ++s)
            if (fk.pvm >> s & 1u) sb_add(vs, "attribute vec4 "), sb_add(vs, kPvmNames[s]), sb_add(vs, ";\n");
        sb_add(vs, "void main() {\n");
        sb_add(vs, "  gl_Position = gl_ModelViewProjectionMatrix * gl_Vertex;\n");
        uint32_t gen_all = 0; // bit per mode code in use
        for (uint32_t u = 0; u < kMaxTexCoords; ++u)
            for (uint32_t c = 0; c < 4u; ++c) gen_all |= 1u << (fk.gen[u] >> (c * 3u) & 7u);
        const bool need_ep = (fm != 0u) || (clip != 0u) || (lit && lm != 0u) || (gen_all & 0x2cu) || attenuate;
        if (need_ep) sb_add(vs, "  vec4 ep = gl_ModelViewMatrix * gl_Vertex;\n");
        if (attenuate) // the distance to the eye is approximated by |ze|, as Mesa does
            sb_add(vs, "  float pd = abs(ep.z);\n  gl_PointSize = clamp(gl_Point.size * inversesqrt("
                       "gl_Point.distanceConstantAttenuation + pd * (gl_Point.distanceLinearAttenuation + "
                       "pd * gl_Point.distanceQuadraticAttenuation)), gl_Point.sizeMin, gl_Point.sizeMax);\n");
        // Texture coordinate generation (GL 2.1 section 2.11.4)
        if (gen_all & 0x38u) {
            sb_add(vs, nrm || (gen_all & 0x28u) ? "  vec3 tn = normalize(gl_NormalMatrix * gl_Normal);\n"
                                                : "  vec3 tn = gl_NormalMatrix * gl_Normal;\n");
            if (gen_all & 0x28u) sb_add(vs, "  vec3 tr = reflect(normalize(ep.xyz), tn);\n");
            if (gen_all & 0x08u) {
                sb_add(vs, "  float tm = 2.0 * sqrt(tr.x * tr.x + tr.y * tr.y + (tr.z + 1.0) * (tr.z + 1.0));\n");
                sb_add(vs, "  vec2 tsph = tm != 0.0 ? tr.xy / tm + 0.5 : vec2(0.5);\n");
            }
        }
        // Coordinate sets the fixed-function texture units or a fragment program read
        for (uint32_t u = 0; u < kMaxTexCoords; ++u) {
            if (!(fk.on(u) || (fk.io >> u & 1u))) continue;
            const char unit[2] = {static_cast<char>('0' + u), 0};
            sb_add(vs, "  {\n    vec4 tc = gl_MultiTexCoord"); sb_add(vs, unit); sb_add(vs, ";\n");
            for (uint32_t c = 0; c < 4u; ++c) {
                const uint32_t m = fk.gen[u] >> (c * 3u) & 7u;
                if (!m) continue;
                const char comp[2] = {"stpq"[c], 0}, plane[2] = {"STRQ"[c], 0}, xyz[2] = {"xyz"[c < 3 ? c : 0], 0};
                sb_add(vs, "    tc."); sb_add(vs, comp); sb_add(vs, " = ");
                if (m == 1u || m == 2u) {
                    sb_add(vs, m == 1u ? "dot(gl_Vertex, gl_ObjectPlane" : "dot(ep, gl_EyePlane");
                    sb_add(vs, plane); sb_add(vs, "["); sb_add(vs, unit); sb_add(vs, "])");
                } else if (m == 3u) {
                    sb_add(vs, "tsph."); sb_add(vs, xyz);
                } else {
                    sb_add(vs, m == 4u ? "tn." : "tr."); sb_add(vs, xyz);
                }
                sb_add(vs, ";\n");
            }
            sb_add(vs, "    gl_TexCoord["); sb_add(vs, unit); sb_add(vs, "] = gl_TextureMatrix["); sb_add(vs, unit);
            sb_add(vs, "] * tc;\n  }\n");
        }
        // Signed eye z, abs() per fragment: a primitive crossing the eye plane must not interpolate |z| (GL 2.1 3.10)
        if ((fk.io & kFfIoFog) || fm != 0u)
            sb_add(vs, fog_coord ? "  gl_FogFragCoord = gl_FogCoord;\n"
                       : fk.io & kFfIoFog ? "  gl_FogFragCoord = abs(ep.z);\n" : "  gl_FogFragCoord = ep.z;\n");
        if (clip != 0u) sb_add(vs, "  gl_ClipVertex = ep;\n");
        if (!lit) {
            sb_add(vs, "  gl_FrontColor = gl_Color;\n");
            if (csum) sb_add(vs, "  gl_FrontSecondaryColor = gl_SecondaryColor;\n");
        } else {
            // GL 2.1 section 2.14.1 per face; colour material members read the vertex colour
            if (lm != 0u) {
                if (nrm) sb_add(vs, "  vec3 N = normalize(gl_NormalMatrix * gl_Normal);\n");
                else     sb_add(vs, "  vec3 N = gl_NormalMatrix * gl_Normal;\n");
                sb_add(vs, local ? "  vec3 VE = -normalize(ep.xyz);\n" : "  vec3 VE = vec3(0.0, 0.0, 1.0);\n");
            }
            for (uint32_t f = 0; f < (two_side ? 2u : 1u); ++f) {
                const char* mat = f ? "gl_BackMaterial." : "gl_FrontMaterial.";
                const bool track = cm && (cm_faces >> f & 1u);
                auto member = [&](const char* var, const char* name, uint32_t bit) {
                    const uint32_t slot = f * 4u + static_cast<uint32_t>(__builtin_ctz(bit));
                    sb_add(vs, "  vec4 "); sb_add(vs, var); sb_add(vs, " = ");
                    if (track && (cm_bits & bit)) sb_add(vs, "gl_Color");
                    else if (fk.pvm >> slot & 1u) sb_add(vs, kPvmNames[slot]);
                    else { sb_add(vs, mat); sb_add(vs, name); }
                    sb_add(vs, ";\n");
                };
                sb_add(vs, "  {\n");
                member("ma", "ambient", 1u), member("md", "diffuse", 2u), member("ms", "specular", 4u);
                member("me", "emission", 8u);
                sb_add(vs, "  vec3 acc = me.rgb + gl_LightModel.ambient.rgb * ma.rgb;\n  vec3 spc = vec3(0.0);\n");
                if (lm != 0u) {
                    sb_add(vs, f ? "  vec3 n = -N;\n" : "  vec3 n = N;\n");
                    sb_add(vs, "  float sh = ");
                    if (fk.pvm >> 8 & 1u) sb_add(vs, f ? "ff_mat8.y" : "ff_mat8.x");
                    else sb_add(vs, mat), sb_add(vs, "shininess");
                    sb_add(vs, ";\n");
                }
                for (uint32_t i = 0; i < 8u; ++i) {
                    if (!((lm >> i) & 1u)) continue;
                    auto ls = [&](const char* m) {
                        sb_add(vs, "gl_LightSource["); sb_add_u(vs, i); sb_add(vs, "]."); sb_add(vs, m);
                    };
                    sb_add(vs, "  {\n    vec4 lp = "); ls("position"); sb_add(vs, ";\n");
                    // Attenuation and spotlight factor scale the whole light (GL 2.1 section 2.14.1)
                    sb_add(vs, "    vec3 L = (lp.w == 0.0) ? normalize(lp.xyz) : normalize(lp.xyz - ep.xyz);\n");
                    sb_add(vs, "    float d = length(lp.xyz - ep.xyz);\n");
                    sb_add(vs, "    float k = (lp.w == 0.0) ? 1.0 : 1.0 / ("); ls("constantAttenuation");
                    sb_add(vs, " + "); ls("linearAttenuation"); sb_add(vs, " * d + "); ls("quadraticAttenuation");
                    sb_add(vs, " * d * d);\n    if ("); ls("spotCutoff"); sb_add(vs, " != 180.0) {\n");
                    sb_add(vs, "      float sd = dot(-L, normalize("); ls("spotDirection"); sb_add(vs, ".xyz));\n");
                    sb_add(vs, "      float se = "); ls("spotExponent"); sb_add(vs, ";\n");
                    sb_add(vs, "      k *= (sd < "); ls("spotCosCutoff");
                    sb_add(vs, ") ? 0.0 : (se == 0.0 ? 1.0 : pow(max(sd, 0.0), se));\n    }\n");
                    sb_add(vs, "    float ndl = max(dot(n, L), 0.0);\n");
                    sb_add(vs, "    acc += k * ("); ls("ambient.rgb"); sb_add(vs, " * ma.rgb + "); ls("diffuse.rgb");
                    sb_add(vs, " * md.rgb * ndl);\n    if (ndl > 0.0) {\n");
                    sb_add(vs, "      float ndh = max(dot(n, normalize(L + VE)), 0.0);\n");
                    sb_add(vs, "      float pf = (ndh > 0.0) ? ((sh > 0.0) ? pow(ndh, sh) : 1.0) : 0.0;\n");
                    sb_add(vs, "      spc += k * "); ls("specular.rgb"); sb_add(vs, " * ms.rgb * pf;\n    }\n  }\n");
                }
                const char* out = f ? "gl_BackColor" : "gl_FrontColor";
                const char* out2 = f ? "gl_BackSecondaryColor" : "gl_FrontSecondaryColor";
                sb_add(vs, "  "); sb_add(vs, out);
                sb_add(vs, sep ? " = vec4(acc, md.a);\n" : " = vec4(acc + spc, md.a);\n"); // vs_variant_id clamps
                sb_add(vs, "  "); sb_add(vs, out2);
                sb_add(vs, sep ? " = vec4(spc, 0.0);\n  }\n" : " = vec4(0.0);\n  }\n");
            }
        }
        sb_add(vs, "}\n");
    }

    // --- Fragment shader ---
    static const char* const kDim[] = {"1D", "2D", "3D", "Cube", "2DRect"};
    for (uint32_t u = 0; u < fk.units(); ++u) {
        if (!fk.unit[u].mode) continue;
        sb_add(fs, "uniform sampler"), sb_add(fs, kDim[fk.unit[u].target]);
        sb_add(fs, fk.unit[u].shadow ? "Shadow ff_tex" : " ff_tex");
        sb_add_u(fs, u), sb_add(fs, ";\n");
    }
    if (af != 0u) sb_add(fs, "uniform float ff_alpha_ref;\n");
    if (pix) sb_add(fs, "uniform sampler2D pix_img;\nuniform vec4 ff_pix_col;\nvarying vec2 pix_tc;\n");
    sb_add(fs, "void main() {\n");
    // Image colour, or a set bitmap bit of the raster colour
    if (pix == 1u) sb_add(fs, "  vec4 c = texture2D(pix_img, pix_tc);\n");
    else if (pix == 2u) sb_add(fs, "  if (texture2D(pix_img, pix_tc).a < 0.5) discard;\n  vec4 c = ff_pix_col;\n");
    else sb_add(fs, "  vec4 c = gl_Color;\n");
    // Every unit samples first: GL_TEXTUREn combiner sources read any enabled unit
    for (uint32_t u = 0; u < fk.units(); ++u) {
        if (!fk.unit[u].mode) continue;
        // s, t and r divide by q (GL 2.1 section 3.8.7); cube maps select by direction (s, t, r)
        sb_add(fs, "  vec4 t"), sb_add_u(fs, u), sb_add(fs, fk.unit[u].shadow ? " = shadow" : " = texture");
        sb_add(fs, kDim[fk.unit[u].target]);
        const bool cube = fk.unit[u].target == kTgtCube;
        sb_add(fs, cube ? "(ff_tex" : "Proj(ff_tex"), sb_add_u(fs, u), sb_add(fs, ", gl_TexCoord["), sb_add_u(fs, u);
        sb_add(fs, cube ? "].stp);\n" : "]);\n");
    }
    for (uint32_t u = 0; u < fk.units(); ++u)
        if (fk.unit[u].mode) ff_tex_env(fs, fk, u);
    if (csum || (lit && (sep || sum)))
        sb_add(fs, noclamp ? "  c.rgb += gl_SecondaryColor.rgb;\n" : "  c.rgb = clamp(c.rgb + gl_SecondaryColor.rgb, 0.0, 1.0);\n");
    if (af != 0u) {
        // Fixed-point buffers compare the alpha rounded to their representation (GL 4.6 compatibility section 17.3.2)
        const uint32_t abits = static_cast<uint32_t>(key >> kFfAlphaBitsShift) & 63u;
        if (abits) {
            sb_add(fs, abits & kAlphaSnorm ? "  float aq = floor(clamp(c.a, -1.0, 1.0) * " : "  float aq = floor(clamp(c.a, 0.0, 1.0) * ");
            sb_add_u(fs, static_cast<uint32_t>(alpha_steps(abits))), sb_add(fs, ".0 + 0.5);\n");
        } else {
            sb_add(fs, "  float aq = c.a;\n");
        }
        const char* cond = "true";
        if (af == 2u) cond = "aq >= ff_alpha_ref";      // LESS -> discard if >=
        else if (af == 3u) cond = "aq != ff_alpha_ref"; // EQUAL
        else if (af == 4u) cond = "aq > ff_alpha_ref";  // LEQUAL
        else if (af == 5u) cond = "aq <= ff_alpha_ref"; // GREATER
        else if (af == 6u) cond = "aq == ff_alpha_ref"; // NOTEQUAL
        else if (af == 7u) cond = "aq < ff_alpha_ref";  // GEQUAL
        sb_add(fs, "  if ("); sb_add(fs, cond); sb_add(fs, ") discard;\n");
    }
    if (fm != 0u) sb_add(fs, "  float fc = abs(gl_FogFragCoord);\n");
    if (fm == 1u) {
        sb_add(fs, "  float f = clamp((gl_Fog.end - fc) * gl_Fog.scale, 0.0, 1.0);\n");
        sb_add(fs, "  c.rgb = mix(gl_Fog.color.rgb, c.rgb, f);\n");
    } else if (fm == 2u) {
        sb_add(fs, "  float f = clamp(exp(-gl_Fog.density * fc), 0.0, 1.0);\n");
        sb_add(fs, "  c.rgb = mix(gl_Fog.color.rgb, c.rgb, f);\n");
    } else if (fm == 3u) {
        sb_add(fs, "  float d = gl_Fog.density * fc;\n");
        sb_add(fs, "  float f = clamp(exp(-d * d), 0.0, 1.0);\n");
        sb_add(fs, "  c.rgb = mix(gl_Fog.color.rgb, c.rgb, f);\n");
    }
    sb_add(fs, "  gl_FragColor = c;\n}\n");
}

} // namespace glint
