// Host test of the NV30 / NV40 fragment program compiler: GLSL shaders compiled by the shared frontend run in the
// fragment processor model (fp_sim.h) from their memory image and in the IR interpreter on random inputs, uniforms
// and texels, for each target, both host byte orders and the pipeline keys (point sprite origin, RSX R8 / RG8
// targets, gl_FragColor to several targets).
// fp_test [rounds [seed]]
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "core/shader/glsl.h"
#include "core/shader/interp.h"
#include "drivers/nv-common/fp/fp.h"
#include "drivers/nv-common/test/fp_sim.h"
#include "drivers/nv-common/vp/vp.h"

namespace usr {
void* malloc(size_t n) { return std::malloc(n); }
void free(void* p) { std::free(p); }
} // namespace usr

namespace {

namespace sh = gpu::shader;
namespace ip = gpu::shader::interp;
namespace fp = fb::nv::fp;

int g_checks = 0, g_fails = 0;
std::string g_test;

void check(bool ok, const char* what, double a = 0, double b = 0) {
    ++g_checks;
    if (ok) return;
    if (++g_fails <= 60) std::printf("FAIL [%s] %s (%g vs %g)\n", g_test.c_str(), what, a, b);
}

uint64_t g_rng = 1;
double rnd() {
    g_rng = g_rng * 6364136223846793005ull + 1442695040888963407ull;
    return static_cast<double>(g_rng >> 11) / 9007199254740992.0;
}
float frand(float lo, float hi) { return static_cast<float>(lo + (hi - lo) * rnd()); }

const char* kVs = "varying vec4 v0, v1, v2, v3;\n"
                  "void main() { gl_Position = gl_Vertex; gl_FrontColor = gl_Color; gl_FrontSecondaryColor = gl_SecondaryColor;\n"
                  " gl_TexCoord[0] = gl_MultiTexCoord0; gl_TexCoord[1] = gl_MultiTexCoord1; gl_TexCoord[2] = gl_MultiTexCoord2;\n"
                  " gl_TexCoord[3] = gl_MultiTexCoord3; gl_TexCoord[4] = gl_MultiTexCoord4;\n"
                  " gl_FogFragCoord = gl_Vertex.x; v0 = gl_Vertex * 2.0; v1 = gl_Color * 3.0; v2 = gl_Normal.xyzx; v3 = gl_MultiTexCoord1; }\n";

enum : uint8_t { kDeclNv30 = 1, kDeclNv40 = 2 };
enum : uint8_t { kVarPcoord = 1, kVarRemap = 2, kVarBroadcast = 4 };

struct Case {
    const char* name;
    const char* fs;
    uint8_t decline = 0;
    uint8_t variants = 0;
    const char* vs = nullptr;
};

const Case kCases[] = {
    {"colour", "void main() { gl_FragColor = gl_Color; }", 0, kVarRemap | kVarBroadcast},
    {"arith", "varying vec4 v0, v1; uniform vec4 k;\n"
              "void main() { gl_FragColor = v0 * k + v1 - v0.wzyx * 0.25 + vec4(k.x / (abs(v1.y) + 1.0)); }", 0, kVarRemap},
    {"swizzle", "varying vec4 v0, v1;\n"
                "void main() { gl_FragColor = vec4(v0.yzx * v1.zxy + v0.zxy, v0.w) + v1.wwxy * v0.yxwz; }"},
    {"dot", "varying vec4 v0, v1, v2;\n"
            "void main() { gl_FragColor = vec4(dot(v0.xyz, v1.zyx), dot(v0, v1), dot(v2.xy, v0.wz), length(v2.xyz)); }"},
    {"normalize", "varying vec4 v0, v1;\n"
                  "void main() { vec3 n = normalize(v0.xyz); vec3 l = normalize(v1.xyz); gl_FragColor = vec4(n * 0.5 + 0.5, max(dot(n, l), 0.0)); }"},
    {"scalar", "varying vec4 v0;\n"
               "void main() { vec4 a = abs(v0) + 0.5; gl_FragColor = vec4(inversesqrt(a.x), exp2(v0.y), log2(a.z), pow(a.w, 1.7)); }"},
    {"sqrt div", "varying vec4 v0, v1;\n"
                 "void main() { vec4 a = abs(v0) + 0.25; gl_FragColor = vec4(sqrt(a.xy), v1.zw / (a.zw + 0.1)); }"},
    {"sqrt zero", "varying vec4 v0;\nvoid main() { gl_FragColor = vec4(sqrt(max(v0.x, 0.0)), sqrt(0.0 * v0.y), 1.0 / v0.z, 0.5); }"},
    {"trig", "varying vec4 v0;\n"
             "void main() { gl_FragColor = vec4(sin(v0.x * 3.0), cos(v0.y * 3.0), sin(v0.z) * cos(v0.w), sin(v0.w * 7.0 + 1.0)); }"},
    {"rounding", "varying vec4 v0;\n"
                 "void main() { vec4 a = v0 * 3.7; gl_FragColor = vec4(floor(a.x), ceil(a.y), fract(a.z), sign(a.w)) + vec4(mod(a.x, 1.3)); }"},
    {"clamp mix", "varying vec4 v0, v1; uniform vec4 k;\n"
                  "void main() { gl_FragColor = clamp(mix(v0, v1, k.x), -0.5, 0.75) + step(v0, v1) + smoothstep(0.0, 1.0, v0.zzzz); }"},
    {"saturate", "varying vec4 v0, v1;\nvoid main() { gl_FragColor = clamp(v0 * v1, 0.0, 1.0); }"},
    {"compare", "varying vec4 v0, v1;\n"
                "void main() { gl_FragColor = vec4(v0.x < v1.x ? 1.0 : 0.25, v0.y >= v1.y ? v0.z : v1.z,\n"
                "  float(v0.z == v0.z), float(v0.w != v1.w && v0.x > 0.0 || v1.y < -0.5)); }"},
    {"if", "varying vec4 v0, v1;\n"
           "void main() { vec4 c = v0; if (v0.x > v1.x) c.xy = v1.yx * 2.0; else c.zw = vec2(0.5, -1.0); gl_FragColor = c; }"},
    {"nested if", "varying vec4 v0, v1; uniform vec4 k;\n"
                  "void main() { vec4 c = vec4(0.0); if (v0.x > 0.0) { c.x = 1.0; if (v0.y > k.y) c.y = v1.y; else { c.z = v1.z; c.w = 2.0; } }\n"
                  " else if (v0.z < 0.0) c = v1; gl_FragColor = c + v0 * 0.125; }"},
    {"output in branch", "varying vec4 v0, v1;\n"
                         "void main() { gl_FragColor = v1; if (v0.x > 0.0) gl_FragColor.xz = v0.yw; }"},
    {"discard", "varying vec4 v0;\nvoid main() { if (v0.x < 0.0) discard; gl_FragColor = v0; }"},
    {"discard in branch", "varying vec4 v0, v1;\n"
                          "void main() { vec4 c = v1; if (v0.y > 0.0) { c = v0; if (v0.x < 0.25) discard; } gl_FragColor = c; }"},
    {"return in branch", "varying vec4 v0, v1;\n"
                         "void main() { gl_FragColor = v1; if (v0.x > 0.0) { gl_FragColor = v0; return; } gl_FragColor.y = 0.5; }"},
    {"texture", "uniform sampler2D s; varying vec4 v0;\nvoid main() { gl_FragColor = texture2D(s, gl_TexCoord[0].xy) * v0; }"},
    {"texture proj", "uniform sampler2D s;\nvoid main() { gl_FragColor = texture2DProj(s, gl_TexCoord[1]); }"},
    {"texture bias", "uniform sampler2D s; varying vec4 v0;\nvoid main() { gl_FragColor = texture2D(s, gl_TexCoord[0].xy, v0.x); }"},
    {"texture units", "uniform sampler2D a, b; uniform samplerCube c; uniform sampler3D d; uniform sampler1D e;\n"
                      "void main() { gl_FragColor = texture2D(a, gl_TexCoord[0].xy) + texture2D(b, gl_TexCoord[1].yx) * 0.5 +\n"
                      " textureCube(c, gl_TexCoord[2].xyz) + texture3D(d, gl_TexCoord[3].xyz) + texture1D(e, gl_TexCoord[4].x); }"},
    {"shadow", "uniform sampler2DShadow a; uniform sampler1DShadow b;\n"
               "void main() { gl_FragColor = shadow2D(a, gl_TexCoord[0].xyz) + shadow1D(b, gl_TexCoord[1].xyz) * 0.5; }"},
    {"dependent", "uniform sampler2D a, b; varying vec4 v0;\n"
                  "void main() { vec4 t = texture2D(a, gl_TexCoord[0].xy); vec4 u = texture2D(b, t.xy * 2.0 - v0.zw);\n"
                  " gl_FragColor = texture2D(a, u.yx + t.zw) + u; }"},
    {"dependent chain", "uniform sampler2D a;\n"
                        "void main() { vec2 c = gl_TexCoord[0].xy; for (int i = 0; i < 5; ++i) c = texture2D(a, c * 1.5).yx + 0.125;\n"
                        " gl_FragColor = vec4(c, 0.0, 1.0); }", kDeclNv30},
    {"rect", "#extension GL_ARB_texture_rectangle : enable\nuniform sampler2DRect r;\n"
             "void main() { gl_FragColor = texture2DRect(r, gl_TexCoord[0].xy * 16.0) + texture2DRectProj(r, gl_TexCoord[1] * 8.0); }"},
    {"texture lod", "#extension GL_ARB_shader_texture_lod : enable\nuniform sampler2D s; varying vec4 v0;\n"
                    "void main() { gl_FragColor = texture2DLod(s, gl_TexCoord[0].xy, v0.y) + texture2DGradARB(s, v0.xy, v0.zw, v0.wz); }",
     kDeclNv30},
    {"fragcoord", "void main() { gl_FragColor = gl_FragCoord * vec4(0.01, 0.02, 1.0, 0.5); }"},
    {"mrt", "varying vec4 v0, v1;\nvoid main() { gl_FragData[0] = v0; gl_FragData[1] = v1 * 2.0; gl_FragData[3] = v0 + v1; }", kDeclNv30},
    {"mrt two", "varying vec4 v0, v1;\nvoid main() { gl_FragData[0] = v0 - v1; gl_FragData[1] = v1 * 2.0; }"},
    {"depth", "varying vec4 v0;\nvoid main() { gl_FragColor = v0; gl_FragDepth = clamp(v0.y * 0.5 + 0.5, 0.0, 1.0); }"},
    {"depth only", "varying vec4 v0;\nvoid main() { gl_FragDepth = v0.x * v0.y + 0.25; }"},
    {"output read", "varying vec4 v0, v1;\nvoid main() { gl_FragColor = v0; gl_FragColor.x += gl_FragColor.y * v1.z; }"},
    {"uniform array", "uniform vec4 k[6]; varying vec4 v0;\n"
                      "void main() { gl_FragColor = k[0] * v0.x + k[3] * v0.y + k[5] * k[2].w + mat4(k[1], k[2], k[3], k[4]) * v0; }"},
    {"uniform index", "uniform vec4 k[6]; varying vec4 v0;\n"
                      "void main() { int i = int(clamp(v0.x * 2.0 + 3.0, 0.0, 5.0)); gl_FragColor = k[i] + k[5 - i].wzyx * v0.y; }"},
    {"temp index", "varying vec4 v0, v1;\n"
                   "void main() { vec4 a[4]; a[0] = v0; a[1] = v1; a[2] = v0 * v1; a[3] = v1 - v0;\n"
                   " int i = int(clamp(v0.y + 2.0, 0.0, 3.0)); a[3 - i].x = 7.0; gl_FragColor = a[i] + a[1]; }"},
    {"integers", "varying vec4 v0; uniform int n; uniform ivec2 m;\n"
                 "void main() { int a = int(v0.x * 4.0); int b = a * n + m.y - m.x / 2; ivec2 c = ivec2(b, a) / 3;\n"
                 " gl_FragColor = vec4(float(b), float(c.x), float(c.y + n), float(-a)); }", kDeclNv30 | kDeclNv40},
    {"integer arith", "varying vec4 v0; uniform int n; uniform ivec2 m;\n"
                      "void main() { int a = int(v0.x * 4.0); int b = a * n + m.y - m.x; ivec2 c = ivec2(b, a) * 3 - m;\n"
                      " gl_FragColor = vec4(float(b), float(c.x), float(c.y + n), float(-a)); }"},
    {"bool uniform", "varying vec4 v0, v1; uniform bool b; uniform bvec2 c;\n"
                     "void main() { gl_FragColor = (b ? v0 : v1) + (c.y && !c.x ? vec4(0.5) : vec4(-0.25)); }"},
    {"fog", "uniform vec4 fc;\nvoid main() { float f = clamp(exp2(-abs(gl_FogFragCoord) * 1.44), 0.0, 1.0);\n"
            " gl_FragColor = vec4(mix(fc.rgb, gl_Color.rgb + gl_SecondaryColor.rgb, f), gl_Color.a); }"},
    {"many temps", "varying vec4 v0, v1, v2, v3;\n"
                   "void main() { vec4 a = v0 * v1, b = v1 * v2, c = v2 * v3, d = v3 * v0, e = a + b, f = c - d, g = e * f, h = a * d;\n"
                   " vec4 i = b * c + g, j = h - e * c; gl_FragColor = a + b + c + d + e + f + g + h + i + j; }"},
    {"loop", "varying vec4 v0; uniform float n;\n"
             "void main() { vec4 c = vec4(0.0); for (float i = 0.0; i < n; i += 1.0) c += v0; gl_FragColor = c; }", kDeclNv30},
    {"loop break", "varying vec4 v0, v1;\n"
                   "void main() { vec4 c = v1; for (int i = 0; i < 16; ++i) { if (c.x > v0.x + 2.0) break; c += abs(v0) * 0.25 + 0.0625; }\n"
                   " gl_FragColor = c; }", kDeclNv30},
    {"loop continue", "varying vec4 v0, v1;\n"
                      "void main() { vec4 c = vec4(0.0); for (int i = 0; i < 8; ++i) { if (float(i) > abs(v0.x) * 4.0) continue; c += v1; }\n"
                      " gl_FragColor = c; }", kDeclNv30},
    {"nested loops", "varying vec4 v0;\n"
                     "void main() { vec4 c = vec4(0.0); for (int i = 0; i < 3; ++i) for (int j = 0; j < 4; ++j) { if (j > i) break; c += v0 * float(i + j); }\n"
                     " gl_FragColor = c; }", kDeclNv30},
    // the 8-bit REP count: loops beyond 255 iterations as REP pairs (g70-validation.md "300 caps at 255")
    {"loop 254", "varying vec4 v0;\n"
                 "void main() { vec4 c = vec4(0.0); for (int i = 0; i < 254; ++i) c += v0 * 0.00390625; gl_FragColor = c; }", kDeclNv30},
    {"loop 255", "varying vec4 v0;\n"
                 "void main() { vec4 c = vec4(0.0); for (int i = 0; i < 255; ++i) c += v0 * 0.00390625; gl_FragColor = c; }", kDeclNv30},
    {"loop 256", "varying vec4 v0;\n"
                 "void main() { vec4 c = vec4(0.0); for (int i = 0; i < 256; ++i) c += v0 * 0.00390625; gl_FragColor = c; }", kDeclNv30},
    {"loop uniform count", "varying vec4 v0; uniform float n;\n" // 252 .. 300 iterations
                           "void main() { vec4 c = vec4(0.0); for (float i = 0.0; i < 252.0 + floor(abs(n) * 24.0); i += 1.0) c += v0 * 0.00390625;\n"
                           " gl_FragColor = c; }", kDeclNv30},
    {"loops nested 3", "varying vec4 v0;\n"
                       "void main() { vec4 c = vec4(0.0); for (int i = 0; i < 2; ++i) for (int j = 0; j < 2; ++j) for (int k = 0; k < 2; ++k)\n"
                       " { if (c.x > v0.y + float(k)) break; c += v0; } gl_FragColor = c; }", kDeclNv30 | kDeclNv40},
    {"loop 300", "varying vec4 v0;\n"
                 "void main() { vec4 c = vec4(0.0); for (int i = 0; i < 300; ++i) c += v0 * 0.00390625; gl_FragColor = c; }", kDeclNv30},
    {"loop 300 break", "varying vec4 v0, v1;\n"
                       "void main() { vec4 c = vec4(0.0); for (int i = 0; i < 1000; ++i) { if (float(i) > 270.0 + abs(v1.x) * 20.0) break;\n"
                       " c += v0 * 0.00390625; } gl_FragColor = c; }", kDeclNv30},
    {"nested loop 300", "varying vec4 v0;\n"
                        "void main() { vec4 c = vec4(0.0); for (int i = 0; i < 2; ++i) for (int j = 0; j < 300; ++j) { if (j > 280 + i * 10) break;\n"
                        " c += v0 * 0.001953125; } gl_FragColor = c; }", kDeclNv30},
    {"return in loop", "varying vec4 v0, v1;\n"
                       "void main() { vec4 c = v1; for (int i = 0; i < 6; ++i) { c += v0; if (c.x > 1.0) { gl_FragColor = c; return; } }\n"
                       " gl_FragColor = -c; }", kDeclNv30},
    {"discard in loop", "varying vec4 v0;\n"
                        "void main() { vec4 c = v0; for (int i = 0; i < 4; ++i) { c = c * 1.5; if (c.y > 3.0) discard; } gl_FragColor = c; }",
     kDeclNv30},
    {"facing", "varying vec4 v0, v1;\nvoid main() { gl_FragColor = gl_FrontFacing ? v0 : v1 * 2.0; }", kDeclNv30},
    {"point coord", "void main() { gl_FragColor = vec4(gl_PointCoord, gl_PointCoord.y * 0.5, 1.0); }", 0, kVarPcoord},
    {"derivative", "varying vec4 v0;\nvoid main() { gl_FragColor = vec4(dFdx(v0.x), dFdy(v0.y), fwidth(v0.z), 1.0); }"},
    {"derivative alpha", "varying vec4 v0, v1;\nvoid main() { vec4 a = v0 * 2.0 - v1; gl_FragColor = vec4(dFdy(-a.wzx), abs(dFdx(a.w))) + v1; }"},
    {"varyings", "varying vec4 v0, v1, v2, v3, v4, v5;\n"
                 "void main() { gl_FragColor = v0 + v1 * 0.5 + v2 * 0.25 + v3 * 0.125 + v4 - v5 + gl_TexCoord[0] + gl_TexCoord[1]; }",
     0, 0,
     "varying vec4 v0, v1, v2, v3, v4, v5;\n"
     "void main() { gl_Position = gl_Vertex; v0 = gl_Vertex; v1 = gl_Color; v2 = gl_Normal.xyzx; v3 = gl_MultiTexCoord0;\n"
     " v4 = gl_MultiTexCoord1; v5 = gl_MultiTexCoord2; gl_TexCoord[0] = gl_MultiTexCoord3; gl_TexCoord[1] = gl_MultiTexCoord4; }\n"},
};

// --- reference and model ---

constexpr uint32_t kRectW = 64, kRectH = 32;

// The texture of every unit: a smooth function of the coordinates; the level of detail moves alpha. Shadow targets
// compare the reference with red.
void texel(uint32_t unit, sh::TexTarget target, const double* c, double ref, double lod, double* out) {
    double s = c[0], t = c[1], r = c[2];
    const bool shadow = target == sh::TexTarget::kShadow1D || target == sh::TexTarget::kShadow2D || target == sh::TexTarget::kShadowRect;
    if (target == sh::TexTarget::k1D || target == sh::TexTarget::kShadow1D) t = r = 0;
    if (target == sh::TexTarget::k2D || target == sh::TexTarget::kRect || target == sh::TexTarget::kShadow2D ||
        target == sh::TexTarget::kShadowRect)
        r = 0;
    out[0] = s * 0.37 + t * 0.11 + unit * 0.05 + r * 0.07;
    out[1] = s * s * 0.1 - t * 0.2 + r * 0.01;
    out[2] = std::sin(s * 1.3) * 0.5 + t * r * 0.01;
    out[3] = 0.25 + 0.01 * lod;
    if (shadow) out[0] = out[1] = out[2] = out[3] = ref <= out[0] ? 1.0 : 0.0;
}
uint8_t coords_of(sh::TexTarget t) {
    switch (t) {
    case sh::TexTarget::k1D: case sh::TexTarget::kShadow1D: return 1;
    case sh::TexTarget::k2D: case sh::TexTarget::kRect: case sh::TexTarget::kShadow2D: case sh::TexTarget::kShadowRect: return 2;
    default: return 3;
    }
}

float bits_f(uint32_t b) {
    float f;
    std::memcpy(&f, &b, 4);
    return f;
}

void ref_tex(void*, const ip::TexReq& q) {
    for (uint32_t l = 0; l < ip::kLanes; ++l) {
        double c[4], v[4], lod = 0;
        for (int k = 0; k < 4; ++k) c[k] = bits_f(q.src[0]->v[k][l]);
        if (q.op == sh::Op::kTxp)
            for (int k = 0; k < 3; ++k) c[k] /= c[3];
        if (q.op == sh::Op::kTxb || q.op == sh::Op::kTxl) lod = bits_f(q.src[1]->v[0][l]);
        if (q.op == sh::Op::kTxd) lod = 0.1 * (std::fabs(bits_f(q.src[1]->v[0][l])) + std::fabs(bits_f(q.src[2]->v[1][l])));
        const double ref = c[coords_of(q.target)];
        if (q.target == sh::TexTarget::kRect || q.target == sh::TexTarget::kShadowRect) c[0] /= kRectW, c[1] /= kRectH;
        texel(q.unit, q.target, c, ref, lod, v);
        for (int k = 0; k < 4; ++k) {
            const float f = static_cast<float>(v[k]);
            std::memcpy(&q.dst->v[k][l], &f, 4);
        }
    }
}

bool finite_small(double v, double lim) { return std::isfinite(v) && std::fabs(v) < lim; }

constexpr float kVpScale[3] = {160.0f, -120.0f, 0.5f}, kVpOffset[3] = {160.0f, 120.0f, 0.5f};

bool int_type(sh::glsl::GlType t) {
    using T = sh::glsl::GlType;
    return t == T::kInt || t == T::kIVec2 || t == T::kIVec3 || t == T::kIVec4;
}
bool bool_type(sh::glsl::GlType t) {
    using T = sh::glsl::GlType;
    return t == T::kBool || t == T::kBVec2 || t == T::kBVec3 || t == T::kBVec4;
}

struct Variant {
    const fp::Target* t;
    fp::Key key;
    std::string name;
};

void run_variant(const Case& c, const sh::glsl::Program& p, const Variant& var, int rounds) {
    const sh::Module& m = p.fs;
    const bool nv40 = var.t->isa == fp::Isa::kNv40;
    g_test = std::string(c.name) + " " + var.name;
    fp::Program prog;
    const char* why = nullptr;
    const bool ok = fp::compile(m, *var.t, var.key, prog, &why);
    const bool expect = !(c.decline & (nv40 ? kDeclNv40 : kDeclNv30));
    check(ok == expect, ok ? "compiled, expected to decline" : why);
    if (std::getenv("FP_TEST_DUMP")) {
        std::vector<char> text(1 << 16);
        sh::dump(m, text.data(), text.size());
        std::printf("== %s\n%s", g_test.c_str(), text.data());
        for (uint32_t i = 0; ok && i < prog.slots(); ++i)
            std::printf("  %3u: %08x %08x %08x %08x\n", i, prog.words[i * 4], prog.words[i * 4 + 1], prog.words[i * 4 + 2],
                        prog.words[i * 4 + 3]);
        if (ok) std::printf("  control %08x\n", prog.control);
    }
    if (!ok) return;
    ip::Program* ipp = ip::create(m);
    check(ipp != nullptr, "interpreter");
    if (!ipp) return;
    ip::Machine mc;
    mc.bind(ipp);
    mc.set_tex(ref_tex, nullptr);
    std::vector<sh::TexTarget> targets(16, sh::TexTarget::k2D);
    for (const sh::Sampler& s : m.samplers) targets[s.unit] = s.target;
    for (int round = 0; round < rounds; ++round) {
        // uniforms: floats, small integers and booleans where the program declares them
        std::vector<std::vector<uint32_t>> buf;
        for (const sh::ConstBuf& cb : m.cbufs) {
            if (buf.size() <= cb.binding) buf.resize(cb.binding + 1u);
            auto& b = buf[cb.binding];
            b.resize(cb.vec4s * 4u);
            for (uint32_t& x : b) {
                const float f = frand(-2, 2);
                std::memcpy(&x, &f, 4);
            }
        }
        for (const sh::glsl::Uniform& u : p.uniforms) {
            const uint32_t off = u.offset[sh::glsl::kLinkFragment];
            if (off == sh::glsl::kNoSlot || buf.empty() || (!int_type(u.type) && !bool_type(u.type))) continue;
            for (uint32_t k = 0; k < u.array; ++k)
                for (uint32_t r = 0; r < u.rows; ++r) {
                    const uint32_t w = off + k * u.col_slots() * 4 + r;
                    if (w >= buf[0].size()) continue;
                    buf[0][w] = bool_type(u.type) ? (rnd() < 0.5 ? 0u : 0xffffffffu)
                                                  : static_cast<uint32_t>(static_cast<int32_t>(rnd() * 9.0) - 4);
                }
        }
        for (const sh::ConstBuf& cb : m.cbufs)
            mc.set_cbuf(cb.binding, reinterpret_cast<const uint8_t*>(buf[cb.binding].data()), buf[cb.binding].size() * 4);
        // inputs planar across the quad (lane = x + 2 y), as interpolated ones are
        float lane_in[sh::kMaxIo][4][4], clip[4][4];
        for (uint32_t i = 0; i < m.inputs.size(); ++i)
            for (int k = 0; k < 4; ++k) {
                const bool unit = m.inputs[i].sem == sh::Sem::kColor || m.inputs[i].sem == sh::Sem::kPointCoord;
                const float b = unit ? frand(0.2f, 0.8f) : frand(-2, 2), dx = unit ? frand(-0.1f, 0.1f) : frand(-1, 1),
                            dy = unit ? frand(-0.1f, 0.1f) : frand(-1, 1);
                for (int l = 0; l < 4; ++l) lane_in[i][l][k] = b + static_cast<float>(l & 1) * dx + static_cast<float>(l >> 1) * dy;
            }
        for (auto& l : clip) l[0] = frand(-2, 2), l[1] = frand(-2, 2), l[2] = frand(-1, 1), l[3] = frand(0.5f, 3);
        const bool front = rnd() < 0.5;
        fpsim::Quad q;
        for (uint32_t i = 0; i < m.inputs.size(); ++i) {
            const sh::Io& io = m.inputs[i];
            int hw = -1;
            switch (io.sem) {
            case sh::Sem::kFragCoord: hw = 0; break;
            case sh::Sem::kColor: hw = 1 + io.index; break;
            case sh::Sem::kFog: hw = 3; break;
            case sh::Sem::kFrontFace: hw = 14; break;
            case sh::Sem::kPointCoord: hw = 4 + prog.pcoord; break;
            default: hw = 4 + fb::nv::vp::texcoord_of(io.sem, io.index, var.t->texcoords); break;
            }
            for (uint32_t l = 0; l < 4; ++l) {
                float ref[4], hwv[4];
                std::memcpy(ref, lane_in[i][l], sizeof(ref));
                std::memcpy(hwv, ref, sizeof(hwv));
                if (io.sem == sh::Sem::kFragCoord) {
                    for (int k = 0; k < 3; ++k) ref[k] = clip[l][k] / clip[l][3] * kVpScale[k] + kVpOffset[k];
                    ref[3] = 1.0f / clip[l][3];
                    std::memcpy(hwv, ref, sizeof(hwv));
                } else if (io.sem == sh::Sem::kFog) {
                    ref[1] = ref[2] = 0, ref[3] = 1;
                    hwv[1] = hwv[2] = hwv[3] = NAN;
                } else if (io.sem == sh::Sem::kFrontFace) {
                    uint32_t b = front ? 0xffffffffu : 0;
                    std::memcpy(&ref[0], &b, 4);
                    hwv[0] = front ? 1.0f : -1.0f, hwv[1] = hwv[2] = hwv[3] = NAN;
                } else if (io.sem == sh::Sem::kPointCoord) {
                    ref[2] = 0, ref[3] = 1;
                    if (var.key.pcoord_flip) hwv[1] = 1.0f - ref[1];
                    hwv[2] = hwv[3] = NAN;
                }
                for (int k = 0; k < 4; ++k) std::memcpy(&mc.in(i)->v[k][l], &ref[k], 4);
                for (int k = 0; k < 4; ++k) q.in[hw][l][k] = hwv[k];
            }
        }
        const uint32_t alive = mc.run(ip::kAllLanes, true);
        // the memory image: uniforms patched in, halfwords swapped as the host writes them
        fpsim::Machine sim;
        sim.cfg.nv40 = nv40, sim.cfg.big_endian = round & 1;
        std::vector<uint32_t> words(prog.words.begin(), prog.words.end());
        for (const fp::Patch& pt : prog.patches) {
            const uint32_t w = pt.index * 4 + pt.comp;
            words[pt.word] = fp::patch_value(pt, pt.buf < buf.size() && w < buf[pt.buf].size() ? buf[pt.buf][w] : 0);
        }
        for (uint32_t& w : words) w = fp::gpu_word(w, sim.cfg.big_endian);
        const fpsim::TexFn tex = [&](uint32_t unit, uint8_t op, const float (*co)[4], const float (*a1)[4], const float (*a2)[4],
                                     float (*res)[4]) {
            for (int l = 0; l < 4; ++l) {
                double cc[4] = {co[l][0], co[l][1], co[l][2], co[l][3]}, v[4], lod = 0;
                if (op == fp::isa::kTxp)
                    for (int k = 0; k < 3; ++k) cc[k] /= cc[3];
                if (op == fp::isa::kTxb || op == fp::isa::kTxlNv40) lod = a1[l][0];
                if (op == fp::isa::kTxd) lod = 0.1 * (std::fabs(a1[l][0]) + std::fabs(a2[l][1]));
                const sh::TexTarget tt = targets[unit];
                const double ref = cc[2]; // the hardware compares with .z
                if (tt == sh::TexTarget::kRect || tt == sh::TexTarget::kShadowRect) cc[0] /= kRectW, cc[1] /= kRectH;
                texel(unit, tt, cc, ref, lod, v);
                for (int k = 0; k < 4; ++k) res[l][k] = static_cast<float>(v[k]);
            }
        };
        const bool ran = sim.run(words, prog.control, q, tex);
        check(ran, sim.err.c_str());
        if (!ran) break;
        check(((prog.control & 0x80) != 0) == prog.kills, "FP_CONTROL KIL");
        for (uint32_t l = 0; l < 4; ++l) {
            const bool ref_alive = alive >> l & 1u;
            check(ref_alive == !sim.killed[l], "kill", ref_alive, !sim.killed[l]);
            if (!ref_alive) continue;
            for (uint32_t oi = 0; oi < m.outputs.size(); ++oi) {
                const sh::Io& io = m.outputs[oi];
                if (io.sem == sh::Sem::kDepth) {
                    const double want = bits_f(mc.out(oi)->v[0][l]);
                    if (!finite_small(want, 1e5)) continue;
                    check(std::fabs(sim.depth[l] - want) <= 1e-4 * (1.0 + std::fabs(want)), "depth", sim.depth[l], want);
                    continue;
                }
                const uint32_t last = io.index == 0 && m.color0_all ? var.key.targets : io.index + 1u;
                for (uint32_t tgt = io.index; tgt < last && tgt < var.t->targets; ++tgt) {
                    uint8_t dmap[4] = {0, 1, 2, 3};
                    if (var.key.remap[tgt] == fp::Remap::kRtoB) dmap[0] = 2, dmap[1] = dmap[2] = dmap[3] = 0xff;
                    if (var.key.remap[tgt] == fp::Remap::kRGtoGB) dmap[0] = 1, dmap[1] = 2, dmap[2] = dmap[3] = 0xff;
                    for (int k = 0; k < 4; ++k) {
                        if (!(io.mask >> k & 1) || dmap[k] == 0xff) continue;
                        const double want = bits_f(mc.out(oi)->v[k][l]);
                        if (!finite_small(want, 6e4)) continue;
                        const double got = sim.color[tgt][l][dmap[k]];
                        check(std::fabs(got - want) <= 2e-3 * (1.0 + std::fabs(want)), "colour", got, want);
                    }
                }
            }
        }
    }
    ip::destroy(ipp);
}

void run_case(const Case& c, int rounds) {
    sh::glsl::Options o;
    o.max_version = 120;
    o.texture_lod = true;
    o.max_texture_coords = 10;
    sh::glsl::Shader v, f;
    const char* vs = c.vs ? c.vs : kVs;
    g_test = c.name;
    if (!sh::glsl::compile(sh::Stage::kVertex, vs, std::strlen(vs), o, v) ||
        !sh::glsl::compile(sh::Stage::kFragment, c.fs, std::strlen(c.fs), o, f)) {
        check(false, (std::string("GLSL: ") + f.log.data() + v.log.data()).c_str());
        return;
    }
    sh::glsl::Program p;
    if (!sh::glsl::link(v, f, nullptr, 0, p)) {
        check(false, (std::string("link: ") + p.log.data()).c_str());
        return;
    }
    for (const fp::Target* t : {&fp::kNv40, &fp::kNv30}) {
        const std::string tn = t->isa == fp::Isa::kNv40 ? "NV40" : "NV30";
        run_variant(c, p, Variant{t, fp::Key{}, tn}, rounds);
        if (c.variants & kVarPcoord) {
            fp::Key k;
            k.pcoord_flip = true;
            run_variant(c, p, Variant{t, k, tn + " lower left"}, rounds);
        }
        if (c.variants & kVarRemap) {
            fp::Key k;
            k.remap[0] = fp::Remap::kRtoB;
            run_variant(c, p, Variant{t, k, tn + " B8"}, rounds);
            k.remap[0] = fp::Remap::kRGtoGB;
            run_variant(c, p, Variant{t, k, tn + " G8B8"}, rounds);
        }
        if (c.variants & kVarBroadcast) {
            fp::Key k;
            k.targets = t->targets;
            k.remap[1] = fp::Remap::kRtoB;
            run_variant(c, p, Variant{t, k, tn + " broadcast"}, rounds);
        }
    }
}

} // namespace

int main(int argc, char** argv) {
    const int rounds = argc > 1 ? std::atoi(argv[1]) : 16;
    g_rng = argc > 2 ? std::strtoull(argv[2], nullptr, 0) : 1;
    const char* only = std::getenv("FP_TEST_ONLY");
    for (const Case& c : kCases)
        if (!only || !std::strcmp(only, c.name)) run_case(c, rounds);
    std::printf("NV FP TEST %s (%d checks, %d failures)\n", g_fails ? "FAIL" : "PASS", g_checks, g_fails);
    return g_fails ? 1 : 0;
}
