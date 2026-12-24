// Host test of the R300 to R500 fragment shader compiler: GLSL shaders compiled by the shared frontend run in the model
// of the shader unit (emu.h) and in the IR interpreter on random inputs, uniforms and texels.
// r300_fs_test [rounds [seed]]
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
#include "drivers/amd-r300/r300_fs.h"
#include "drivers/amd-r300/test/emu.h"

namespace usr {
void* malloc(size_t n) { return std::malloc(n); }
void free(void* p) { std::free(p); }
} // namespace usr

namespace {

namespace sh = gpu::shader;
namespace ip = gpu::shader::interp;
namespace fs = fb::r300::fs;
namespace us = fb::r300::us;

int g_checks = 0, g_fails = 0;
std::string g_test;

void check(bool ok, const char* what, double a = 0, double b = 0) {
    ++g_checks;
    if (ok) return;
    if (++g_fails <= 40) std::printf("FAIL [%s] %s (%g vs %g)\n", g_test.c_str(), what, a, b);
}

uint64_t g_rng = 1;
double rnd() {
    g_rng = g_rng * 6364136223846793005ull + 1442695040888963407ull;
    return static_cast<double>(g_rng >> 11) / 9007199254740992.0;
}
float frand(float lo, float hi) { return static_cast<float>(lo + (hi - lo) * rnd()); }

// --- shaders ---

const char* kVs = "varying vec4 v0, v1, v2, v3;\n"
                  "void main() { gl_Position = gl_Vertex; gl_FrontColor = gl_Color; gl_FrontSecondaryColor = gl_SecondaryColor;\n"
                  " gl_TexCoord[0] = gl_MultiTexCoord0; gl_TexCoord[1] = gl_MultiTexCoord1; gl_TexCoord[2] = gl_MultiTexCoord2;\n"
                  " gl_TexCoord[3] = gl_MultiTexCoord3; gl_TexCoord[4] = gl_MultiTexCoord4;\n"
                  " gl_FogFragCoord = gl_Vertex.x; v0 = gl_Vertex * 2.0; v1 = gl_Color * 3.0; v2 = gl_Normal.xyzx; v3 = gl_MultiTexCoord1; }\n";

struct Case {
    const char* name;
    const char* fs;
    uint8_t decline; // bit 0: on the R300, bit 1: on the R500
};

const Case kCases[] = {
    {"colour", "void main() { gl_FragColor = gl_Color; }", 0},
    {"arith", "varying vec4 v0, v1; uniform vec4 k;\n"
              "void main() { gl_FragColor = v0 * k + v1 - v0.wzyx * 0.25 + vec4(k.x / (abs(v1.y) + 1.0)); }", 0},
    {"swizzle", "varying vec4 v0, v1;\n"
                "void main() { gl_FragColor = vec4(v0.yzx * v1.zxy + v0.zxy, v0.w) + v1.wwxy * v0.yxwz; }", 0},
    {"dot", "varying vec4 v0, v1, v2;\n"
            "void main() { gl_FragColor = vec4(dot(v0.xyz, v1.zyx), dot(v0, v1), dot(v2.xy, v0.wz), length(v2.xyz)); }", 0},
    {"normalize", "varying vec4 v0, v1;\n"
                  "void main() { vec3 n = normalize(v0.xyz); vec3 l = normalize(v1.xyz); gl_FragColor = vec4(n * 0.5 + 0.5, max(dot(n, l), 0.0)); }", 0},
    {"scalar", "varying vec4 v0;\n"
               "void main() { vec4 a = abs(v0) + 0.5; gl_FragColor = vec4(inversesqrt(a.x), exp2(v0.y), log2(a.z), pow(a.w, 1.7)); }", 0},
    {"sqrt div", "varying vec4 v0, v1;\n"
                 "void main() { vec4 a = abs(v0) + 0.25; gl_FragColor = vec4(sqrt(a.xy), v1.zw / (a.zw + 0.1)); }", 0},
    {"trig", "varying vec4 v0;\n"
             "void main() { gl_FragColor = vec4(sin(v0.x * 3.0), cos(v0.y * 3.0), sin(v0.z) * cos(v0.w), sin(v0.w * 7.0 + 1.0)); }", 0},
    {"rounding", "varying vec4 v0;\n"
                 "void main() { vec4 a = v0 * 3.7; gl_FragColor = vec4(floor(a.x), ceil(a.y), fract(a.z), sign(a.w)) + vec4(mod(a.x, 1.3)); }", 0},
    {"clamp mix", "varying vec4 v0, v1; uniform vec4 k;\n"
                  "void main() { gl_FragColor = clamp(mix(v0, v1, k.x), -0.5, 0.75) + step(v0, v1) + smoothstep(0.0, 1.0, v0.zzzz); }", 0},
    {"compare", "varying vec4 v0, v1;\n"
                "void main() { gl_FragColor = vec4(v0.x < v1.x ? 1.0 : 0.25, v0.y >= v1.y ? v0.z : v1.z,\n"
                "  float(v0.z == v0.z), float(v0.w != v1.w && v0.x > 0.0 || v1.y < -0.5)); }", 0},
    {"if", "varying vec4 v0, v1;\n"
           "void main() { vec4 c = v0; if (v0.x > v1.x) c.xy = v1.yx * 2.0; else c.zw = vec2(0.5, -1.0); gl_FragColor = c; }", 0},
    {"nested if", "varying vec4 v0, v1; uniform vec4 k;\n"
                  "void main() { vec4 c = vec4(0.0); if (v0.x > 0.0) { c.x = 1.0; if (v0.y > k.y) c.y = v1.y; else { c.z = v1.z; c.w = 2.0; } }\n"
                  " else if (v0.z < 0.0) c = v1; gl_FragColor = c + v0 * 0.125; }", 0},
    {"discard", "varying vec4 v0;\nvoid main() { if (v0.x < 0.0) discard; gl_FragColor = v0; }", 0},
    {"discard in branch", "varying vec4 v0, v1;\n"
                          "void main() { vec4 c = v1; if (v0.y > 0.0) { c = v0; if (v0.x < 0.25) discard; } gl_FragColor = c; }", 0},
    {"texture", "uniform sampler2D s; varying vec4 v0;\nvoid main() { gl_FragColor = texture2D(s, gl_TexCoord[0].xy) * v0; }", 0},
    {"texture proj", "uniform sampler2D s;\nvoid main() { gl_FragColor = texture2DProj(s, gl_TexCoord[1]); }", 0},
    {"texture bias", "uniform sampler2D s; varying vec4 v0;\nvoid main() { gl_FragColor = texture2D(s, gl_TexCoord[0].xy, v0.x); }", 0},
    {"texture units", "uniform sampler2D a, b; uniform samplerCube c; uniform sampler3D d; uniform sampler1D e;\n"
                      "void main() { gl_FragColor = texture2D(a, gl_TexCoord[0].xy) + texture2D(b, gl_TexCoord[1].yx) * 0.5 +\n"
                      " textureCube(c, gl_TexCoord[2].xyz) + texture3D(d, gl_TexCoord[3].xyz) + texture1D(e, gl_TexCoord[4].x); }", 0},
    {"dependent", "uniform sampler2D a, b; varying vec4 v0;\n"
                  "void main() { vec4 t = texture2D(a, gl_TexCoord[0].xy); vec4 u = texture2D(b, t.xy * 2.0 - v0.zw);\n"
                  " gl_FragColor = texture2D(a, u.yx + t.zw) + u; }", 0},
    {"dependent chain", "uniform sampler2D a;\n"
                        "void main() { vec2 c = gl_TexCoord[0].xy; for (int i = 0; i < 5; ++i) c = texture2D(a, c * 1.5).yx + 0.125;\n"
                        " gl_FragColor = vec4(c, 0.0, 1.0); }", 3}, // R500 flow control is not used yet
    {"rect", "#extension GL_ARB_texture_rectangle : enable\nuniform sampler2DRect r;\n"
             "void main() { gl_FragColor = texture2DRect(r, gl_TexCoord[0].xy * 16.0) + texture2DRectProj(r, gl_TexCoord[1] * 8.0); }", 0},
    {"fragcoord", "void main() { gl_FragColor = gl_FragCoord * vec4(0.01, 0.02, 1.0, 0.5); }", 0},
    {"mrt", "varying vec4 v0, v1;\nvoid main() { gl_FragData[0] = v0; gl_FragData[1] = v1 * 2.0; gl_FragData[3] = v0 + v1; }", 0},
    {"depth", "varying vec4 v0;\nvoid main() { gl_FragColor = v0; gl_FragDepth = clamp(v0.y * 0.5 + 0.5, 0.0, 1.0); }", 0},
    {"uniform array", "uniform vec4 k[6]; varying vec4 v0;\n"
                      "void main() { gl_FragColor = k[0] * v0.x + k[3] * v0.y + k[5] * k[2].w + mat4(k[1], k[2], k[3], k[4]) * v0; }", 0},
    {"fog", "uniform vec4 fc;\nvoid main() { float f = clamp(exp2(-abs(gl_FogFragCoord) * 1.44), 0.0, 1.0);\n"
            " gl_FragColor = vec4(mix(fc.rgb, gl_Color.rgb + gl_SecondaryColor.rgb, f), gl_Color.a); }", 0},
    {"many temps", "varying vec4 v0, v1, v2, v3;\n"
                   "void main() { vec4 a = v0 * v1, b = v1 * v2, c = v2 * v3, d = v3 * v0, e = a + b, f = c - d, g = e * f, h = a * d;\n"
                   " vec4 i = b * c + g, j = h - e * c; gl_FragColor = a + b + c + d + e + f + g + h + i + j; }", 0},
    {"loop", "varying vec4 v0; uniform float n;\n"
             "void main() { vec4 c = vec4(0.0); for (float i = 0.0; i < n; i += 1.0) c += v0; gl_FragColor = c; }", 3},
    {"dot scaled", "varying vec4 v0, v1;\nvoid main() { vec3 d = vec3(4.0 * dot(v0.rgb * 0.25, v1.rgb * 0.25 - 0.1));\n"
                   " gl_FragColor = vec4(clamp(d, 0.0, 1.0), clamp(d * 2.0, 0.0, 1.0).r); }", 0},
    {"dot scaled tex", "uniform sampler2D t3;\nvoid main() { vec4 x3 = texture2DProj(t3, gl_TexCoord[3]); vec4 c;\n"
     " { vec3 rgb = clamp((vec3(4.0 * dot(vec3(vec4(0.0588235296,0.941176474,0.0274509806,0.70588237).a) - 0.5, (1.0 - x3.rgb) - 0.5))) * 1.0, 0.0, 1.0);\n"
     "   float a = clamp((vec3(4.0 * dot(vec3(vec4(0.0588235296,0.941176474,0.0274509806,0.70588237).a) - 0.5, (1.0 - x3.rgb) - 0.5))) * 2.0, 0.0, 1.0).r;\n"
     "   c = vec4(rgb, a); }\n gl_FragColor = c; }", 0},
    // R500 MDH/MDV of linear inputs, where coarse and fine derivatives agree; R3xx/R4xx have none
    {"derivative", "varying vec4 v0;\nvoid main() { gl_FragColor = vec4(dFdx(v0.x), dFdy(v0.y), fwidth(v0.z), 1.0); }", 1},
    {"derivative alpha", "varying vec4 v0, v1;\nvoid main() { vec4 a = v0 * 2.0 - v1; gl_FragColor = vec4(dFdy(-a.wzx), abs(dFdx(a.w))) + v1; }", 1},
};

// --- the reference and the card ---

constexpr uint32_t kRectW = 64, kRectH = 32;
struct Uniforms {
    std::vector<std::vector<float>> buf; // by binding
};

// The texture of every unit: a smooth function of the coordinates; the lod bias moves alpha
void texel(uint32_t unit, sh::TexTarget target, const double* c, double lod, double* out) {
    double s = c[0], t = c[1], r = c[2];
    if (target == sh::TexTarget::k1D) t = r = 0;
    if (target == sh::TexTarget::k2D || target == sh::TexTarget::kRect) r = 0;
    out[0] = s * 0.37 + t * 0.11 + unit * 0.05 + r * 0.07;
    out[1] = s * s * 0.1 - t * 0.2 + r * 0.01;
    out[2] = std::sin(s * 1.3) * 0.5 + t * r * 0.01;
    out[3] = 0.25 + 0.01 * lod;
}

struct Ref {
    const sh::Module* m;
};
void ref_tex(void* user, const ip::TexReq& q) {
    const sh::Module& m = *static_cast<const Ref*>(user)->m;
    (void)m;
    for (uint32_t l = 0; l < ip::kLanes; ++l) {
        double c[4], v[4];
        for (int k = 0; k < 4; ++k) {
            float f;
            std::memcpy(&f, &q.src[0]->v[k][l], 4);
            c[k] = f;
        }
        double lod = 0;
        if (q.op == sh::Op::kTxp)
            for (int k = 0; k < 3; ++k) c[k] /= c[3];
        if (q.op == sh::Op::kTxb || q.op == sh::Op::kTxl) {
            float f;
            std::memcpy(&f, &q.src[1]->v[0][l], 4);
            lod = f;
        }
        if (q.target == sh::TexTarget::kRect) c[0] /= kRectW, c[1] /= kRectH;
        texel(q.unit, q.target, c, lod, v);
        for (int k = 0; k < 4; ++k) {
            const float f = static_cast<float>(v[k]);
            std::memcpy(&q.dst->v[k][l], &f, 4);
        }
    }
}

struct Lane {
    float in[sh::kMaxIo][4]; // IR inputs
    float clip[4];           // the clip position of kFragCoord
};

float bits_f(uint32_t b) {
    float f;
    std::memcpy(&f, &b, 4);
    return f;
}

constexpr float kVpScale[3] = {160.0f, -120.0f, 0.5f}, kVpOffset[3] = {160.0f, 120.0f, 0.5f};

bool finite_small(double v) { return std::isfinite(v) && std::fabs(v) < 1e5; }

// The words of the compiled program in the model, the levels decoded from US_CONFIG and US_CODE_ADDR as the card does
void run_model(const fs::Program& prog, bool r500, const std::vector<float>& consts, emu::UsQuad& q) {
    const uint32_t nconst = static_cast<uint32_t>(consts.size() / 4);
    if (r500) {
        const emu::R500Prog p{prog.r500.data(), 0, static_cast<uint32_t>(prog.r500.size() / 6 - 1), consts.data(), nconst, prog.prog.temps, prog.targets, prog.depth};
        return emu::us_r500(p, q);
    }
    const us::R300Code& c = prog.r300;
    std::vector<uint32_t> k(consts.size());
    for (size_t i = 0; i < consts.size(); ++i) k[i] = us::float24(consts[i]);
    emu::R300Prog p{c.tex, c.rgb_addr, c.alpha_addr, c.rgb_inst, c.alpha_inst, 32, 64, k.data(), nconst};
    const uint32_t nlevel = c.config & 7;
    for (uint32_t i = 3 - nlevel; i < 4; ++i) {
        const uint32_t a = c.addr[i], co = c.offset;
        const uint32_t ntex = i > 3 - nlevel || (c.config & 8) ? (a >> 17 & 31) + 1 : 0;
        p.levels.push_back({(co >> 13 & 31) + (a >> 12 & 31), ntex, (co & 63) + (a & 63), (a >> 6 & 63) + 1, (a >> 22 & 1) != 0, (a >> 23 & 1) != 0});
    }
    p.temps = prog.prog.temps, p.targets = prog.targets, p.w = prog.depth;
    emu::us_r300(p, q);
}

void run_case(const Case& c, int rounds) {
    sh::glsl::Options o;
    o.max_version = 120;
    sh::glsl::Shader v, f;
    const std::string fsrc = c.fs;
    if (!sh::glsl::compile(sh::Stage::kVertex, kVs, std::strlen(kVs), o, v) ||
        !sh::glsl::compile(sh::Stage::kFragment, fsrc.data(), fsrc.size(), o, f)) {
        check(false, (std::string("GLSL: ") + f.log.data()).c_str());
        return;
    }
    sh::glsl::Program p;
    if (!sh::glsl::link(v, f, nullptr, 0, p)) {
        check(false, (std::string("link: ") + p.log.data()).c_str());
        return;
    }
    const sh::Module& m = p.fs;
    for (int r500 = 0; r500 < 2; ++r500) {
        g_test = std::string(c.name) + (r500 ? " R500" : " R300");
        fs::Key key;
        key.r500 = r500;
        key.targets = 4;
        fs::Program prog;
        const char* why = nullptr;
        const bool ok = fs::compile(m, key, prog, &why);
        const bool expect = !(c.decline >> r500 & 1);
        check(ok == expect, ok ? "compiled, expected to decline" : why);
        if (!ok) continue;
        ip::Program* ipp = ip::create(m);
        check(ipp != nullptr, "interpreter");
        if (!ipp) continue;
        ip::Machine mc;
        mc.bind(ipp);
        Ref ref{&m};
        mc.set_tex(ref_tex, &ref);
        for (int round = 0; round < rounds; ++round) {
            // uniforms
            Uniforms u;
            for (const sh::ConstBuf& cb : m.cbufs) {
                if (u.buf.size() <= cb.binding) u.buf.resize(cb.binding + 1u);
                auto& b = u.buf[cb.binding];
                b.resize(cb.vec4s * 4u);
                for (float& x : b) x = frand(-2, 2);
                mc.set_cbuf(cb.binding, reinterpret_cast<const uint8_t*>(b.data()), b.size() * 4);
            }
            // inputs planar across the quad (lane = x + 2 y), as interpolated ones are: coarse and fine derivatives agree
            Lane lane[4];
            for (size_t i = 0; i < std::size(lane[0].in); ++i)
                for (int k = 0; k < 4; ++k) {
                    const float b = frand(-2, 2), dx = frand(-1, 1), dy = frand(-1, 1);
                    for (int l = 0; l < 4; ++l) lane[l].in[i][k] = b + static_cast<float>(l & 1) * dx + static_cast<float>(l >> 1) * dy;
                }
            for (Lane& l : lane) {
                l.clip[0] = frand(-2, 2), l.clip[1] = frand(-2, 2), l.clip[2] = frand(-1, 1), l.clip[3] = frand(0.5f, 3);
            }
            for (uint32_t i = 0; i < m.inputs.size(); ++i)
                for (uint32_t l = 0; l < 4; ++l) {
                    float val[4];
                    if (m.inputs[i].sem == sh::Sem::kFragCoord) {
                        for (int k = 0; k < 3; ++k) val[k] = lane[l].clip[k] / lane[l].clip[3] * kVpScale[k] + kVpOffset[k];
                        val[3] = 1.0f / lane[l].clip[3];
                    } else {
                        std::memcpy(val, lane[l].in[i], sizeof(val));
                    }
                    for (int k = 0; k < 4; ++k) std::memcpy(&mc.in(i)->v[k][l], &val[k], 4);
                }
            const uint32_t alive = mc.run(ip::kAllLanes, true);
            // the card
            emu::UsQuad q;
            for (const fs::Input& in : prog.inputs)
                for (int l = 0; l < 4; ++l)
                    for (int k = 0; k < 4; ++k) q.t[l][in.temp].v[k] = in.io == fs::kWpos ? lane[l].clip[k] : lane[l].in[in.io][k];
            std::vector<float> consts(prog.consts.size() * 4);
            for (uint32_t i = 0; i < prog.consts.size(); ++i) {
                const fs::Const& k = prog.consts[i];
                for (int j = 0; j < 4; ++j) {
                    float x = 0;
                    switch (k.kind) {
                    case fs::ConstKind::kImm: x = k.imm[j]; break;
                    case fs::ConstKind::kCbuf: x = k.index * 4 + j < u.buf[k.buf].size() ? u.buf[k.buf][k.index * 4 + j] : 0.0f; break;
                    case fs::ConstKind::kRectScale: x = j == 0 ? 1.0f / kRectW : j == 1 ? 1.0f / kRectH : 0.0f; break;
                    case fs::ConstKind::kWposScale: x = j < 3 ? kVpScale[j] : 0.0f; break;
                    case fs::ConstKind::kWposOffset: x = j < 3 ? kVpOffset[j] : 0.0f; break;
                    }
                    consts[i * 4 + j] = x;
                }
            }
            std::vector<sh::TexTarget> targets(fs::kUnits, sh::TexTarget::k2D);
            for (const sh::Sampler& s : m.samplers) targets[s.unit] = s.target;
            std::string err;
            q.fail = [&](const std::string& e) { err = e; };
            q.sample = [&](uint32_t unit, uint32_t op, const emu::Vec4* cc, emu::Vec4* res) {
                for (int l = 0; l < 4; ++l) {
                    double co[4] = {cc[l].v[0], cc[l].v[1], cc[l].v[2], cc[l].v[3]}, lod = 0;
                    const uint32_t base = op & 7u; // bit 3: UNSCALED, texel coordinates of a rectangle
                    if (base == us::kTexProj)
                        for (int k = 0; k < 3; ++k) co[k] /= co[3];
                    if (base == us::kTexLodBias || base == 5) lod = co[3];
                    if (op & 8u) co[0] /= kRectW, co[1] /= kRectH;
                    texel(unit, targets[unit], co, lod, res[l].v);
                }
            };
            run_model(prog, r500, consts, q);
            check(err.empty(), err.c_str());
            if (!err.empty()) break;
            for (uint32_t l = 0; l < 4; ++l) {
                const bool ref_alive = alive >> l & 1u;
                check(ref_alive == !q.killed[l], "kill", ref_alive, !q.killed[l]);
                if (!ref_alive) continue;
                for (uint32_t oi = 0; oi < m.outputs.size(); ++oi) {
                    const sh::Io& io = m.outputs[oi];
                    const int target = io.sem == sh::Sem::kColor ? io.index : -1;
                    for (int k = 0; k < (target < 0 ? 1 : 4); ++k) {
                        const double want = bits_f(mc.out(oi)->v[k][l]);
                        const double got = target < 0 ? q.depth[l] : q.target(static_cast<uint32_t>(target), static_cast<int>(l)).v[k];
                        if (!finite_small(want)) continue;
                        const double tol = (r500 ? 2e-5 : 3e-3) * (1.0 + std::fabs(want));
                        check(std::fabs(got - want) <= tol, target < 0 ? "depth" : "colour", got, want);
                    }
                }
            }
        }
        ip::destroy(ipp);
    }
}

} // namespace

int main(int argc, char** argv) {
    const int rounds = argc > 1 ? std::atoi(argv[1]) : 16;
    g_rng = argc > 2 ? std::strtoull(argv[2], nullptr, 0) : 1;
    for (const Case& c : kCases) run_case(c, rounds);
    std::printf("R300 FS TEST %s (%d checks, %d failures)\n", g_fails ? "FAIL" : "PASS", g_checks, g_fails);
    return g_fails ? 1 : 0;
}
