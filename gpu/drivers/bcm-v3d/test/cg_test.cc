// Host test of the V3D shader compiler: IR modules compiled for 4.2 and 7.1, run in the QPU simulator and
// compared with the IR interpreter
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/bcm-v3d/compiler.h"
#include "core/shader/interp.h"
#include "qpu_sim.h"

#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>
#include <vector>

namespace usr {
void* malloc(size_t n) { return std::malloc(n); }
void free(void* p) { std::free(p); }
} // namespace usr

using namespace fb::v3d;
namespace sh = gpu::shader;
namespace ip = gpu::shader::interp;
using v3dsim::f;
using v3dsim::u;
using v3dsim::kLanes;

namespace {

int failures = 0, checks = 0, test_fails = 0;

#define EXPECT(c, ...)                                                                                                 \
    do {                                                                                                               \
        ++checks;                                                                                                      \
        if (!(c)) {                                                                                                    \
            ++failures;                                                                                                \
            if (++test_fails <= 3) {                                                                                   \
                std::printf("FAIL %s:%d [%s v%u]: %s: ", __FILE__, __LINE__, cur_test.c_str(), cur_ver, #c);         \
                std::printf(__VA_ARGS__);                                                                              \
                std::printf("\n");                                                                                     \
            }                                                                                                          \
        }                                                                                                              \
    } while (0)

std::string cur_test;
uint32_t cur_ver = 0;
bool verbose = false;

void dump(uint32_t ver, const Program& p) {
    for (size_t i = 0; i < p.code.size(); ++i) {
        char b[200];
        qpu::disasm(ver, p.code[i], b, sizeof(b));
        std::printf("  %3zu: %016llx  %s\n", i, (unsigned long long)p.code[i], b);
    }
}

// Test resources the uniforms and TMU model refer to
struct TexDims {
    uint32_t w = 16, h = 8, d = 4, layers = 3, levels = 4;
};
struct Env {
    std::map<uint16_t, std::vector<uint32_t>> cbuf;
    TexDims tex[8];
    float vp[4] = {100.0f, -60.0f, 0.5f, 0.5f}; // x, y, z scale, z offset (before the granularity)
    float fy_scale = 1.0f, fy_off = 0.0f;
};

uint32_t resolve(uint32_t ver, const Uniform& un, const Env& e) {
    const float gran = ver == qpu::kVer42 ? 256.0f : 64.0f;
    switch (un.kind) {
    case UniformKind::kConstant: return un.value;
    case UniformKind::kCbufWord: {
        auto it = e.cbuf.find(uint16_t(un.a));
        if (it == e.cbuf.end() || un.b / 4 >= it->second.size()) return 0;
        return it->second[un.b / 4];
    }
    case UniformKind::kCbufAddr: return 0x40000000u | un.a << 20;
    case UniformKind::kTexConfigP0: case UniformKind::kTexConfigP1: return (0x80u | un.a) << 24 | un.value;
    case UniformKind::kTexWidth: return e.tex[un.a].w;
    case UniformKind::kTexHeight: return e.tex[un.a].h;
    case UniformKind::kTexDepth: return e.tex[un.a].d;
    case UniformKind::kTexLayers: return e.tex[un.a].layers;
    case UniformKind::kTexLevels: return e.tex[un.a].levels;
    case UniformKind::kViewportXScale: return u(e.vp[0] * gran);
    case UniformKind::kViewportYScale: return u(e.vp[1] * gran);
    case UniformKind::kViewportZScale: return u(e.vp[2]);
    case UniformKind::kViewportZOffset: return u(e.vp[3]);
    case UniformKind::kFragCoordYScale: return u(e.fy_scale);
    case UniformKind::kFragCoordYOffset: return u(e.fy_off);
    }
    return 0xdeadbeef;
}

// Texture model shared by both sides: a function of what the lookup carries
struct TexIn {
    uint32_t unit = 0;
    bool txf = false, cube = false, shadow = false;
    int mode = 0; // 0 implicit, 1 bias, 2 lod
    float c[3] = {}, layer = 0, lodb = 0, ref = 0;
    int32_t ic[3] = {}, ilayer = 0, ilod = 0;
    int off[3] = {};
};
void texel(const TexIn& t, uint32_t out[4]) {
    if (t.txf) {
        out[0] = uint32_t(t.ic[0] + 16 * t.ic[1] + 256 * t.ic[2] + 4096 * t.ilod) + t.unit * 65536;
        out[1] = uint32_t(t.ilayer);
        out[2] = uint32_t(t.ic[0] - t.ic[1]);
        out[3] = 7;
        return;
    }
    out[0] = u(t.c[0] + 2.0f * t.c[1] + 4.0f * t.c[2] + 8.0f * t.layer + 100.0f * float(t.unit));
    out[1] = u(t.c[0] * t.c[1] - t.c[2]);
    out[2] = u(t.lodb * float(t.mode) + 0.5f * float(t.off[0]) + 0.25f * float(t.off[1]) + 0.125f * float(t.off[2]));
    out[3] = u(float(t.mode) + (t.cube ? 10.0f : 0.0f) + (t.shadow ? (t.ref <= t.c[0] ? 100.0f : 200.0f) : 0.0f));
}

struct Layout {
    int dims, layer, ref; // -1 none, -2 ref in s1.y
    bool cube;
};
Layout layout(sh::TexTarget t) {
    using T = sh::TexTarget;
    switch (t) {
    case T::k1D: return {1, -1, -1, false};
    case T::k2D: case T::kRect: return {2, -1, -1, false};
    case T::k3D: return {3, -1, -1, false};
    case T::kCube: return {3, -1, -1, true};
    case T::k1DArray: return {1, 1, -1, false};
    case T::k2DArray: return {2, 2, -1, false};
    case T::kCubeArray: return {3, 3, -1, true};
    case T::kShadow1D: return {1, -1, 2, false};
    case T::kShadow2D: case T::kShadowRect: return {2, -1, 2, false};
    case T::kShadowCube: return {3, -1, 3, true};
    case T::kShadow2DArray: return {2, 2, 3, false};
    case T::kShadow1DArray: return {1, 1, 2, false};
    case T::kShadowCubeArray: return {3, 3, -2, true};
    default: return {2, -1, -1, false};
    }
}

// IR interpreter side of the model
void ir_tex(void* user, const ip::TexReq& q) {
    const Env& e = *static_cast<const Env*>(user);
    const Layout L = layout(q.target);
    for (uint32_t l = 0; l < ip::kLanes; ++l) {
        uint32_t o[4] = {};
        if (q.op == sh::Op::kTxs) {
            const TexDims& d = e.tex[q.unit];
            const uint32_t lod = q.src[0]->v[0][l];
            if (lod < d.levels) {
                auto mn = [&](uint32_t x) { return (x >> lod) ? x >> lod : 1u; };
                o[0] = mn(d.w), o[3] = d.levels;
                if (q.target == sh::TexTarget::k1DArray || q.target == sh::TexTarget::kShadow1DArray) o[1] = d.layers;
                else if (L.dims >= 2 || L.cube) o[1] = mn(d.h);
                if (q.target == sh::TexTarget::k3D) o[2] = mn(d.d);
                else if (L.layer >= 0 && L.dims >= 2) o[2] = d.layers;
            }
        } else {
            TexIn t;
            t.unit = q.unit, t.cube = L.cube, t.txf = q.op == sh::Op::kTxf, t.shadow = L.ref != -1;
            t.mode = q.op == sh::Op::kTxb ? 1 : q.op == sh::Op::kTxl ? 2 : 0;
            const float qd = q.op == sh::Op::kTxp ? f(q.src[0]->v[3][l]) : 1.0f;
            for (int k = 0; k < L.dims; ++k) {
                t.c[k] = f(q.src[0]->v[k][l]) / qd;
                t.ic[k] = int32_t(q.src[0]->v[k][l]) + (t.txf && q.offset ? q.offset[k] : 0);
                t.off[k] = !t.txf && q.offset ? q.offset[k] : 0;
            }
            if (L.layer >= 0) t.layer = f(q.src[0]->v[L.layer][l]), t.ilayer = int32_t(q.src[0]->v[L.layer][l]);
            if (L.ref == -2) t.ref = f(q.src[1]->v[1][l]);
            else if (L.ref >= 0) t.ref = f(q.src[0]->v[L.ref][l]) / (L.ref == 3 ? 1.0f : qd);
            if (t.mode) t.lodb = f(q.src[1]->v[0][l]);
            if (t.txf) t.ilod = int32_t(q.src[1]->v[0][l]);
            texel(t, o);
        }
        for (int c = 0; c < 4; ++c) q.dst->v[c][l] = o[c];
    }
}

// Simulator side: the lookup from the TMU registers and config parameters
void sim_tmu(const Env& e, const v3dsim::TmuReq& r, uint32_t (*out)[kLanes]) {
    namespace W = qpu::waddr;
    if (r.retire == W::kTmuau) {
        for (int l = 0; l < kLanes; ++l) {
            const uint32_t a = r.reg[0][l], bind = (a >> 20) & 0x3ff, off = a & 0xfffff;
            auto it = e.cbuf.find(uint16_t(bind));
            for (int c = 0; c < 4; ++c) {
                const uint32_t i = off / 4 + uint32_t(c);
                out[c][l] = it != e.cbuf.end() && i < it->second.size() ? it->second[i] : 0xbad0bad0u;
            }
        }
        return;
    }
    const uint32_t p2 = r.cfg.size() > 2 ? r.cfg[2] : 15u << 20;
    auto reg = [&](uint8_t w) -> const v3dsim::L16* { return (r.mask >> (w - W::kTmuc) & 1) ? &r.reg[w - W::kTmuc] : nullptr; };
    for (int l = 0; l < kLanes; ++l) {
        TexIn t;
        t.unit = (r.cfg[0] >> 24) & 0x7f;
        t.txf = r.retire == W::kTmusf, t.cube = r.retire == W::kTmuscm;
        const auto* s = &r.reg[r.retire - W::kTmuc];
        const auto *tt = reg(W::kTmut), *rr = reg(W::kTmur), *ii = reg(W::kTmui), *bb = reg(W::kTmub), *dd = reg(W::kTmudref);
        t.c[0] = f((*s)[l]), t.ic[0] = int32_t((*s)[l]);
        if (tt) t.c[1] = f((*tt)[l]), t.ic[1] = int32_t((*tt)[l]);
        if (rr) t.c[2] = f((*rr)[l]), t.ic[2] = int32_t((*rr)[l]);
        if (ii) t.layer = f((*ii)[l]), t.ilayer = int32_t((*ii)[l]);
        if (dd) t.shadow = true, t.ref = f((*dd)[l]);
        if (bb) {
            t.mode = r.retire == W::kTmuslod || (t.cube && (p2 & 2)) ? 2 : 1;
            t.lodb = f((*bb)[l]), t.ilod = int32_t((*bb)[l]);
        }
        for (int k = 0; k < 3; ++k) t.off[k] = int(int32_t(p2 << (20 - 4 * k)) >> 28);
        uint32_t o[4];
        texel(t, o);
        for (int c = 0; c < 4; ++c) out[c][l] = o[c];
    }
}

bool close(uint32_t got, uint32_t want, bool is_float, float tol) {
    if (got == want) return true;
    if (!is_float) return false;
    const float g = f(got), w = f(want);
    if (std::isnan(g) && std::isnan(w)) return true;
    const float d = std::fabs(g - w), m = std::fabs(w) > 1.0f ? std::fabs(w) : 1.0f;
    return d <= tol * m;
}

// Lane positions: four 2x2 quads side by side, lane x + 2 y within its quad
int lane_x(int l) { return (l >> 2) * 2 + (l & 1); }
int lane_y(int l) { return (l >> 1) & 1; }
float lane_val(int l, int k) { return 0.25f * float(l) - 1.5f + 0.375f * float(k) - 0.0625f * float((l * 7 + k * 3) % 5); }

struct FsOpts {
    float tol = 2e-5f;
    bool is_float = true;       // compare colours as floats
    uint32_t msf = 0xffff;      // covered lanes
    uint32_t back = 0;          // back facing lanes
    bool expect_fail = false;
    float want_scale = 1.0f;    // expected value factor, e.g. ddy under a flipped y
    uint32_t only_ver = 0;
};

void run_fs(const char* name, const sh::Module& m, const FsKey& key, Env& env, const FsOpts& opt = {}) {
    cur_test = name;
    for (uint32_t ver : {qpu::kVer42, qpu::kVer71}) {
        if (opt.only_ver && ver != opt.only_ver) continue;
        cur_ver = ver, test_fails = 0;
        Program p;
        const char* why = nullptr;
        const bool ok = compile_fs(ver, m, key, p, &why);
        if (opt.expect_fail) {
            EXPECT(!ok, "compile was expected to fail");
            if (!ok && verbose) std::printf("  %s v%u: fails as expected: %s\n", name, ver, why);
            continue;
        }
        EXPECT(ok, "compile failed: %s", why ? why : "?");
        if (!ok) continue;
        v3dsim::Sim s;
        s.ver = ver, s.fs = true, s.threads = p.threads, s.single_seg = p.single_seg;
        s.code.assign(p.code.data(), p.code.data() + p.code.size());
        for (const Uniform& un : p.uniforms) s.unif.push_back(resolve(ver, un, env));
        s.tmu = [&](const v3dsim::TmuReq& r, uint32_t (*o)[kLanes]) { sim_tmu(env, r, o); };
        for (int l = 0; l < kLanes; ++l) {
            s.payload_w[l] = u(0.75f + 0.03125f * float(l));
            s.payload_wc[l] = u(0.8125f + 0.03125f * float(l));
            s.payload_z[l] = u(0.125f + 0.015625f * float(l));
            s.msf[l] = opt.msf >> l & 1;
            s.revf[l] = opt.back >> l & 1;
            s.fxcd[l] = u(float(lane_x(l)) + 0.5f);
            s.fycd[l] = u(float(lane_y(l)) + 0.5f);
        }
        const bool v71 = ver == qpu::kVer71;
        for (int l = 0; l < kLanes; ++l) {
            s.rf[v71 ? 3 : 0][l] = s.payload_w[l], s.rf[1][l] = s.payload_wc[l], s.rf[2][l] = s.payload_z[l];
        }
        // interpreter inputs from the same varyings
        ip::Program* prog = ip::create(m);
        EXPECT(prog, "interp create");
        if (!prog) continue;
        ip::Machine mach;
        mach.bind(prog);
        for (auto& [b, words] : env.cbuf) mach.set_cbuf(b, reinterpret_cast<const uint8_t*>(words.data()), words.size() * 4);
        mach.set_tex(ir_tex, &env);
        auto set_in = [&](uint32_t i, uint32_t c, int l, uint32_t v) { mach.in(i, 0, uint32_t(l) / 4)->v[c][l % 4] = v; };
        auto vary = [&](int k, int l) { return u(lane_val(l, k + 3) * 0.5f + 0.25f); };
        auto coefc = [&](int k, int l) { return u(lane_val(l, k) + 0.125f * float(k)); };
        auto interp_val = [&](const VaryingSlot& vs, int k, int l) {
            const float v = f(vary(k, l)), c = f(coefc(k, l));
            if (vs.interp == sh::Interp::kFlat) return u(c);
            if (vs.interp == sh::Interp::kNoPerspective) return u(v + c);
            return u(v * f(vs.centroid ? s.payload_wc[l] : s.payload_w[l]) + c);
        };
        int k = 0;
        bool point = false;
        for (const sh::Io& io : m.inputs) point |= io.sem == sh::Sem::kPointCoord;
        float pc[2][kLanes] = {};
        if (p.uses_implicit_point_line_varyings) {
            for (int c = 0; c < 2; ++c, ++k) {
                v3dsim::L16 a, b;
                for (int l = 0; l < kLanes; ++l) {
                    a[l] = vary(k, l), b[l] = coefc(k, l);
                    pc[c][l] = f(vary(k, l)) * f(s.payload_w[l]) + f(coefc(k, l));
                }
                s.varyings.push_back({a, b});
            }
        }
        std::vector<std::array<uint32_t, kLanes>> slot_val;
        for (size_t i = 0; i < p.fs_inputs.size(); ++i, ++k) {
            v3dsim::L16 a, b;
            std::array<uint32_t, kLanes> val;
            for (int l = 0; l < kLanes; ++l) a[l] = vary(k, l), b[l] = coefc(k, l), val[l] = interp_val(p.fs_inputs[i], k, l);
            s.varyings.push_back({a, b});
            slot_val.push_back(val);
        }
        for (uint32_t i = 0; i < m.inputs.size(); ++i) {
            const sh::Io& io = m.inputs[i];
            for (int l = 0; l < kLanes; ++l) {
                switch (io.sem) {
                case sh::Sem::kFragCoord:
                    set_in(i, 0, l, s.fxcd[l]);
                    set_in(i, 1, l, u(f(s.fycd[l]) * env.fy_scale + env.fy_off));
                    set_in(i, 2, l, s.payload_z[l]);
                    set_in(i, 3, l, u(1.0f / f(s.payload_w[l])));
                    break;
                case sh::Sem::kFrontFace: set_in(i, 0, l, s.revf[l] ? 0 : ~0u); break;
                case sh::Sem::kPointCoord:
                    set_in(i, 0, l, u(pc[0][l]));
                    set_in(i, 1, l, u(key.point_coord_upper_left ? 1.0f - pc[1][l] : pc[1][l]));
                    break;
                case sh::Sem::kSampleMask: set_in(i, 0, l, s.msf[l]); break;
                case sh::Sem::kHelper: set_in(i, 0, l, s.msf[l] ? 0 : ~0u); break;
                default:
                    for (uint32_t c = 0; c < 4; ++c) {
                        uint32_t front = 0, backv = 0;
                        bool hf = false, hb = false;
                        for (size_t j = 0; j < p.fs_inputs.size(); ++j) {
                            const VaryingSlot& vs = p.fs_inputs[j];
                            if (vs.index != io.index || vs.comp != c) continue;
                            if (vs.sem == io.sem) front = slot_val[j][l], hf = true;
                            if (key.two_side && io.sem == sh::Sem::kColor && vs.sem == sh::Sem::kBackColor) backv = slot_val[j][l], hb = true;
                        }
                        if (hf) set_in(i, c, l, hb && s.revf[l] ? backv : front);
                    }
                }
            }
        }
        (void)point;
        const bool sim_ok = s.run();
        EXPECT(sim_ok, "sim: %s (after %llu instructions)", s.error.c_str(), (unsigned long long)s.executed);
        if (!sim_ok || verbose) dump(ver, p);
        const uint32_t done = mach.run(0xffff, true);
        if (!sim_ok) {
            ip::destroy(prog);
            continue;
        }
        // TLB writes back into render targets
        uint32_t got[8][4][kLanes] = {}, got_z[kLanes] = {};
        uint32_t written[8] = {}, msf_at[kLanes] = {};
        bool z_written = false;
        for (size_t w = 0; w < s.tlb.size();) {
            const v3dsim::TlbWrite& t = s.tlb[w];
            EXPECT(t.u, "TLB write without config");
            const uint32_t cfg = t.config, type = (cfg >> 6) & 3;
            if (type == 2) {
                z_written = true;
                for (int l = 0; l < kLanes; ++l) got_z[l] = t.value[l], msf_at[l] = t.msf[l];
                ++w;
                continue;
            }
            const uint32_t rt = 7 - ((cfg >> 3) & 7);
            if (type == 0) {
                const uint32_t n = (cfg & 3) + 1;
                for (uint32_t c = 0; c < n && w < s.tlb.size(); ++c, ++w)
                    for (int l = 0; l < kLanes; ++l) got[rt][c][l] = s.tlb[w].value[l], msf_at[l] = s.tlb[w].msf[l];
                written[rt] = n;
            } else {
                const uint32_t n = (cfg & 1) ? 2 : 1;
                for (uint32_t c = 0; c < n && w < s.tlb.size(); ++c, ++w)
                    for (int l = 0; l < kLanes; ++l) {
                        const uint32_t v = s.tlb[w].value[l];
                        got[rt][2 * c][l] = u(v3dsim::from_half(uint16_t(v)));
                        got[rt][2 * c + 1][l] = u(v3dsim::from_half(uint16_t(v >> 16)));
                        msf_at[l] = s.tlb[w].msf[l];
                    }
                written[rt] = n * 2;
            }
        }
        EXPECT(s.tlb.size() > 0, "no TLB write");
        const uint32_t max_rt = ver == qpu::kVer42 ? 4 : 8;
        for (uint32_t rt = 0; rt < max_rt; ++rt) {
            if (key.rt[rt] == RtWrite::kNone) continue;
            uint32_t o = ~0u;
            for (uint32_t i = 0; i < m.outputs.size(); ++i)
                if (m.outputs[i].sem == sh::Sem::kColor && m.outputs[i].index == (m.color0_all ? 0 : rt)) o = i;
            if (o == ~0u) continue;
            EXPECT(written[rt], "render target %u not written", rt);
            uint32_t ncomp = 1;
            for (uint32_t c = 0; c < 4; ++c)
                if (m.outputs[o].mask >> c & 1) ncomp = c + 1;
            for (int l = 0; l < kLanes; ++l) {
                bool alive = done >> l & 1;
                if (key.sample_alpha_to_coverage) {
                    uint32_t c0 = ~0u;
                    for (uint32_t i = 0; i < m.outputs.size(); ++i)
                        if (m.outputs[i].sem == sh::Sem::kColor && m.outputs[i].index == 0) c0 = i;
                    alive &= (v3dsim::ftoc(f(mach.out(c0, uint32_t(l) / 4)->v[3][l % 4])) & s.msf[l]) != 0;
                }
                EXPECT(alive == (msf_at[l] != 0), "lane %d discard: interp %d sim msf %u", l, alive, msf_at[l]);
                if (!alive) continue;
                for (uint32_t c = 0; c < ncomp && c < written[rt]; ++c) {
                    uint32_t want = mach.out(o, uint32_t(l) / 4)->v[c][l % 4];
                    if (opt.want_scale != 1.0f) want = u(f(want) * opt.want_scale);
                    if (key.clamp_color) want = u(std::fmin(std::fmax(f(want), 0.0f), 1.0f));
                    if (key.rt[rt] == RtWrite::kF16) want = u(v3dsim::from_half(v3dsim::to_half(f(want))));
                    const float tol = key.rt[rt] == RtWrite::kF16 ? std::max(opt.tol, 1e-3f) : opt.tol;
                    EXPECT(close(got[rt][c][l], want, opt.is_float, tol), "rt %u comp %u lane %d: got %08x (%g) want %08x (%g)",
                           rt, c, l, got[rt][c][l], f(got[rt][c][l]), want, f(want));
                }
            }
        }
        for (uint32_t i = 0; i < m.outputs.size(); ++i) {
            if (m.outputs[i].sem != sh::Sem::kDepth) continue;
            EXPECT(z_written && p.writes_z, "depth not written");
            for (int l = 0; l < kLanes && z_written; ++l)
                if (done >> l & 1) {
                    const uint32_t want = mach.out(i, uint32_t(l) / 4)->v[0][l % 4];
                    EXPECT(close(got_z[l], want, true, opt.tol), "depth lane %d: got %g want %g", l, f(got_z[l]), f(want));
                }
        }
        if (test_fails && !verbose) dump(ver, p);
        if (verbose) std::printf("  %s v%u: %zu instructions, %zu uniforms, %u threads\n", name, ver, p.code.size(), p.uniforms.size(), p.threads);
        ip::destroy(prog);
    }
}

struct VsOpts {
    float tol = 2e-5f;
    bool expect_fail = false;
    bool coord = true; // also the coordinate shader
};

void run_vs(const char* name, const sh::Module& m, const VsKey& key0, Env& env, const VsOpts& opt = {}) {
    cur_test = name;
    for (uint32_t ver : {qpu::kVer42, qpu::kVer71}) {
        cur_ver = ver, test_fails = 0;
        for (int coord = 0; coord < (opt.coord ? 2 : 1); ++coord) {
            Program p;
            const char* why = nullptr;
            const bool ok = compile_vs(ver, m, key0, coord, p, &why);
            if (opt.expect_fail) {
                EXPECT(!ok, "compile was expected to fail");
                continue;
            }
            EXPECT(ok, "compile (%s) failed: %s", coord ? "coord" : "render", why ? why : "?");
            if (!ok) continue;
            v3dsim::Sim s;
            s.ver = ver, s.threads = p.threads, s.single_seg = p.single_seg;
            s.code.assign(p.code.data(), p.code.data() + p.code.size());
            for (const Uniform& un : p.uniforms) s.unif.push_back(resolve(ver, un, env));
            s.tmu = [&](const v3dsim::TmuReq& r, uint32_t (*o)[kLanes]) { sim_tmu(env, r, o); };
            ip::Program* prog = ip::create(m);
            ip::Machine mach;
            mach.bind(prog);
            for (auto& [b, words] : env.cbuf) mach.set_cbuf(b, reinterpret_cast<const uint8_t*>(words.data()), words.size() * 4);
            mach.set_tex(ir_tex, &env);
            // VPM input rows: instance id, vertex id, then the attributes in location order
            auto attr = [&](uint32_t loc, uint32_t c, int l) { return u(lane_val(l, int(loc * 4 + c)) * 2.0f); };
            std::vector<std::array<uint32_t, kLanes>> rows;
            auto row = [&](auto fn) {
                std::array<uint32_t, kLanes> r;
                for (int l = 0; l < kLanes; ++l) r[l] = fn(l);
                rows.push_back(r);
            };
            if (p.uses_iid) row([](int) { return 3u; });
            if (p.uses_vid) row([](int l) { return uint32_t(100 + l); });
            for (uint32_t a = 0; a < kMaxVsAttribs; ++a) {
                if (a == 0 && coord && p.vattr_sizes[0] == 0 && (p.uses_iid || p.uses_vid)) row([](int) { return 0u; });
                for (uint32_t c = 0; c < p.vattr_sizes[a]; ++c)
                    row([&](int l) { return attr(a, (key0.swap_rb >> a & 1) && (c == 0 || c == 2) ? 2 - c : c, l); });
            }
            for (auto& r : rows) s.vpm_in.insert(s.vpm_in.end(), r.begin(), r.end());
            for (uint32_t i = 0; i < m.inputs.size(); ++i) {
                const sh::Io& io = m.inputs[i];
                for (int l = 0; l < kLanes; ++l)
                    for (uint32_t c = 0; c < 4; ++c) {
                        uint32_t v = 0;
                        if (io.sem == sh::Sem::kVertexId) v = c == 0 ? uint32_t(100 + l) : 0;
                        else if (io.sem == sh::Sem::kInstanceId) v = c == 0 ? 3u : 0;
                        else {
                            const uint32_t have = key0.attr_size[io.index] ? key0.attr_size[io.index] : 4;
                            v = c < have ? attr(io.index, c, l) : c == 3 ? (key0.attr_int >> io.index & 1 ? 1u : u(1.0f)) : 0u;
                        }
                        mach.in(i, 0, uint32_t(l) / 4)->v[c][l % 4] = v;
                    }
            }
            const bool sim_ok = s.run();
            EXPECT(sim_ok, "sim (%s): %s", coord ? "coord" : "render", s.error.c_str());
            if (!sim_ok || verbose) dump(ver, p);
            mach.run(0xffff, false);
            if (!sim_ok) {
                ip::destroy(prog);
                continue;
            }
            uint32_t pos = ~0u, psz = ~0u;
            for (uint32_t i = 0; i < m.outputs.size(); ++i) {
                if (m.outputs[i].sem == sh::Sem::kPosition) pos = i;
                if (m.outputs[i].sem == sh::Sem::kPointSize) psz = i;
            }
            const float gran = ver == qpu::kVer42 ? 256.0f : 64.0f;
            auto out = [&](uint32_t o, uint32_t c, int l) { return mach.out(o, uint32_t(l) / 4)->v[c][l % 4]; };
            auto vpm = [&](uint32_t r, int l) { return r * kLanes + uint32_t(l) < s.vpm_out.size() ? s.vpm_out[r * kLanes + uint32_t(l)] : 0xfeedfaceu; };
            uint32_t rowi = 0;
            for (int l = 0; l < kLanes; ++l) {
                rowi = 0;
                const float x = f(out(pos, 0, l)), y = f(out(pos, 1, l)), z = f(out(pos, 2, l)), w = f(out(pos, 3, l));
                const float rcp = 1.0f / w;
                if (coord) {
                    for (uint32_t c = 0; c < 4; ++c, ++rowi)
                        EXPECT(close(vpm(rowi, l), out(pos, c, l), true, opt.tol), "clip pos %u lane %d: %g want %g", c, l,
                               f(vpm(rowi, l)), f(out(pos, c, l)));
                }
                for (int c = 0; c < 2; ++c, ++rowi) {
                    const float t = (c ? y : x) * (env.vp[c] * gran) * rcp;
                    const int32_t want = ver == qpu::kVer42 ? int32_t(std::floor(t)) : int32_t(std::nearbyint(t));
                    const int32_t g = int32_t(vpm(rowi, l));
                    EXPECT(std::abs(g - want) <= 1, "screen %c lane %d: %d want %d", c ? 'y' : 'x', l, g, want);
                }
                if (!coord) {
                    const float zs = z * env.vp[2] * rcp + env.vp[3];
                    EXPECT(close(vpm(rowi, l), u(zs), true, opt.tol), "zs lane %d: %g want %g", l, f(vpm(rowi, l)), zs);
                    ++rowi;
                    EXPECT(close(vpm(rowi, l), u(rcp), true, opt.tol), "1/wc lane %d", l);
                    ++rowi;
                }
                if (p.point_size_in_vpm) {
                    EXPECT(close(vpm(rowi, l), out(psz, 0, l), true, opt.tol), "point size lane %d", l);
                    ++rowi;
                }
                if (!coord)
                    for (uint32_t i = 0; i < key0.num_varyings; ++i, ++rowi) {
                        const VaryingSlot& v = key0.varyings[i];
                        uint32_t want = 0;
                        for (uint32_t o = 0; o < m.outputs.size(); ++o)
                            if (m.outputs[o].sem == v.sem && m.outputs[o].index == v.index) want = out(o, v.comp, l);
                        EXPECT(close(vpm(rowi, l), want, true, opt.tol), "varying %u lane %d: %08x (%g) want %08x (%g)", i, l,
                               vpm(rowi, l), f(vpm(rowi, l)), want, f(want));
                    }
            }
            EXPECT(p.vpm_output_size * 8 >= rowi, "VPM output size %u sectors for %u rows", p.vpm_output_size, rowi);
            if (test_fails && !verbose) dump(ver, p);
            if (verbose) std::printf("  %s v%u %s: %zu instructions, %u threads\n", name, ver, coord ? "coord" : "render", p.code.size(), p.threads);
            ip::destroy(prog);
        }
    }
}

// IR builder shorthands
using sh::Op;
sh::Src R(uint32_t r, uint8_t s = sh::kSwzId) { return sh::rsrc(r, s); }
sh::Src I(uint32_t i, uint8_t s = sh::kSwzId) { return sh::isrc(i, s); }
sh::Src X(uint32_t r) { return sh::rsrc(r, sh::swz_rep(0)); }
sh::Src Y(uint32_t r) { return sh::rsrc(r, sh::swz_rep(1)); }
sh::Dst D(uint32_t r, uint8_t m = sh::kMaskAll) { return sh::rdst(r, m); }
sh::Dst O(uint32_t o, uint8_t m = sh::kMaskAll) { return sh::odst(o, m); }

FsKey key_f32(uint32_t rts = 1) {
    FsKey k;
    for (uint32_t i = 0; i < rts; ++i) k.rt[i] = RtWrite::kF32;
    return k;
}

// ---- fragment shader tests

void t_fs_const() {
    for (RtWrite w : {RtWrite::kF32, RtWrite::kF16}) {
        sh::Module m;
        m.stage = sh::Stage::kFragment;
        const uint32_t o = m.output(sh::Sem::kColor, 0);
        m.emit(Op::kMov, O(o), sh::msrc(m.imm_f(0.25f, 0.5f, 1.0f, -2.0f)));
        FsKey k;
        k.rt[0] = w;
        Env e;
        run_fs(w == RtWrite::kF32 ? "fs const f32" : "fs const f16", m, k, e);
    }
}

void t_fs_varyings() {
    sh::Module m;
    m.stage = sh::Stage::kFragment;
    const uint32_t a = m.input(sh::Sem::kGeneric, 0, sh::Interp::kSmooth);
    const uint32_t b = m.input(sh::Sem::kGeneric, 1, sh::Interp::kFlat, 0x3);
    const uint32_t c = m.input(sh::Sem::kTexCoord, 0, sh::Interp::kNoPerspective, 0x5);
    const uint32_t o = m.output(sh::Sem::kColor, 0);
    const uint32_t t = m.temp();
    m.emit(Op::kAdd, D(t), I(a), I(b, sh::swz(0, 1, 1, 0)));
    m.emit(Op::kMad, D(t, 0x3), R(t), I(c, sh::swz(0, 2, 0, 2)), I(a, sh::swz(3, 2, 1, 0)));
    m.emit(Op::kMov, O(o), R(t));
    Env e;
    run_fs("fs varyings", m, key_f32(), e);
}

void t_fs_float_ops() {
    struct Case {
        const char* name;
        Op op;
        int srcs;
        float tol;
    };
    const Case cs[] = {
        {"mul", Op::kMul, 2, 2e-6f}, {"min", Op::kMin, 2, 0}, {"max", Op::kMax, 2, 0}, {"dp3", Op::kDp3, 2, 1e-5f},
        {"dp4", Op::kDp4, 2, 1e-5f}, {"dp2", Op::kDp2, 2, 1e-5f}, {"rcp", Op::kRcp, 1, 1e-5f}, {"rsq", Op::kRsq, 1, 1e-4f},
        {"sqrt", Op::kSqrt, 1, 1e-4f}, {"exp2", Op::kExp2, 1, 1e-5f}, {"log2", Op::kLog2, 1, 1e-4f},
        {"pow", Op::kPow, 2, 1e-4f}, {"sin", Op::kSin, 1, 2e-5f}, {"cos", Op::kCos, 1, 2e-5f},
        {"floor", Op::kFloor, 1, 0}, {"ceil", Op::kCeil, 1, 0}, {"fract", Op::kFract, 1, 1e-6f},
        {"trunc", Op::kTrunc, 1, 0}, {"round", Op::kRound, 1, 0}, {"sign", Op::kSign, 1, 0},
        {"div", Op::kDiv, 2, 1e-5f}, {"slt", Op::kSlt, 2, 0}, {"sge", Op::kSge, 2, 0}, {"seq", Op::kSeq, 2, 0},
        {"sne", Op::kSne, 2, 0}, {"sle", Op::kSle, 2, 0}, {"sgt", Op::kSgt, 2, 0},
    };
    for (const Case& c : cs) {
        sh::Module m;
        m.stage = sh::Stage::kFragment;
        const uint32_t a = m.input(sh::Sem::kGeneric, 0);
        const uint32_t b = m.input(sh::Sem::kGeneric, 1, sh::Interp::kFlat);
        const uint32_t o = m.output(sh::Sem::kColor, 0);
        const uint32_t t = m.temp(2);
        // positive operands for the logs and roots, mixed signs elsewhere
        const bool pos = c.op == Op::kLog2 || c.op == Op::kRsq || c.op == Op::kSqrt || c.op == Op::kPow;
        if (pos) m.emit(Op::kMov, D(t), sh::abs(I(a)));
        else m.emit(Op::kMul, D(t), I(a), sh::msrc(m.imm_f(3.0f, -2.5f, 7.0f, 0.5f)));
        m.emit(Op::kMov, D(t + 1), I(b));
        if (c.op == Op::kPow) m.emit(Op::kMul, D(t + 1), R(t + 1), sh::msrc(m.imm_f(0.5f, 0.5f, 0.5f, 0.5f)));
        sh::Inst& in = m.emit(c.op, O(o), R(t), c.srcs > 1 ? R(t + 1, sh::swz(1, 0, 3, 2)) : sh::Src{});
        (void)in;
        Env e;
        FsOpts op;
        op.tol = c.tol > 0 ? c.tol : 1e-7f;
        run_fs((std::string("fs ") + c.name).c_str(), m, key_f32(), e, op);
    }
    // source modifiers and saturate
    sh::Module m;
    m.stage = sh::Stage::kFragment;
    const uint32_t a = m.input(sh::Sem::kGeneric, 0);
    const uint32_t o = m.output(sh::Sem::kColor, 0);
    const uint32_t t = m.temp();
    m.emit(Op::kAdd, D(t), sh::neg(I(a)), sh::abs(I(a, sh::swz(1, 2, 3, 0))));
    m.emit(Op::kMul, D(t, 0x3), sh::neg(R(t)), sh::neg(sh::abs(I(a))));
    sh::Inst& s = m.emit(Op::kAdd, O(o), R(t), sh::neg(I(a, sh::swz(3, 3, 1, 1))));
    s.dst.sat = true;
    Env e;
    run_fs("fs modifiers sat", m, key_f32(), e);
}

void t_fs_int_ops() {
    sh::Module m;
    m.stage = sh::Stage::kFragment;
    const uint32_t a = m.input(sh::Sem::kGeneric, 0);
    const uint32_t o0 = m.output(sh::Sem::kColor, 0), o1 = m.output(sh::Sem::kColor, 1), o2 = m.output(sh::Sem::kColor, 2);
    const uint32_t i = m.temp(), j = m.temp(), r = m.temp(), q = m.temp();
    const uint32_t k = m.imm_u(3, 0xfffffff0u, 70000, 5);
    m.emit(Op::kMul, D(i), I(a), sh::msrc(m.imm_f(100.0f, -1000.0f, 33.0f, 70000.0f)));
    m.emit(Op::kF2I, D(i), R(i));
    m.emit(Op::kIMul, D(j), R(i), sh::msrc(k));
    m.emit(Op::kIAdd, D(j, 0x1), R(j), sh::msrc(m.imm_u(0x12345678, 0, 0, 0)));
    m.emit(Op::kIShr, D(j, 0x2), R(j), sh::msrc(k, sh::swz_rep(0)));
    m.emit(Op::kUShr, D(j, 0x4), R(j), sh::msrc(k, sh::swz_rep(3)));
    m.emit(Op::kShl, D(j, 0x8), R(j), sh::msrc(k, sh::swz_rep(0)));
    m.emit(Op::kXor, D(r), R(j), R(i, sh::swz(1, 0, 3, 2)));
    m.emit(Op::kIMin, D(r, 0x1), R(r), R(i));
    m.emit(Op::kUMax, D(r, 0x2), R(r), R(i));
    m.emit(Op::kIAbs, D(r, 0x4), R(i));
    m.emit(Op::kINeg, D(r, 0x8), R(i));
    m.emit(Op::kILt, D(q, 0x1), R(i), R(i, sh::swz_rep(1)));
    m.emit(Op::kULt, D(q, 0x2), R(i), R(i, sh::swz_rep(2)));
    m.emit(Op::kIGe, D(q, 0x4), R(i), sh::msrc(k, sh::swz_rep(2)));
    m.emit(Op::kINe, D(q, 0x8), R(i), R(i, sh::swz_rep(3)));
    m.emit(Op::kSel, D(q, 0x3), R(q), R(j), R(r));
    m.emit(Op::kNot, D(q, 0x4), R(q));
    m.emit(Op::kOr, O(o0), R(r), R(j));
    m.emit(Op::kAnd, O(o1), R(q), R(j, sh::swz(3, 2, 1, 0)));
    m.emit(Op::kI2F, O(o2, 0x3), R(r));
    m.emit(Op::kU2F, O(o2, 0x4), R(j));
    m.emit(Op::kF2U, O(o2, 0x8), I(a, sh::swz_rep(2)));
    FsKey key = key_f32(3);
    Env e;
    FsOpts op;
    op.is_float = false;
    sh::Module& mm = m;
    (void)mm;
    run_fs("fs int ops", m, key, e, op);
}

void t_fs_cf() {
    // if/else on a lane value, nested if, ret in control flow
    sh::Module m;
    m.stage = sh::Stage::kFragment;
    const uint32_t a = m.input(sh::Sem::kGeneric, 0);
    const uint32_t o = m.output(sh::Sem::kColor, 0);
    const uint32_t t = m.temp(), c = m.temp();
    m.emit(Op::kMov, D(t), sh::msrc(m.imm_f(1, 2, 3, 4)));
    m.emit(Op::kSlt, D(c), I(a), sh::msrc(m.imm_f(0, 0, 0.5f, 0)));
    m.emit(Op::kIf, {}, X(c));
    m.emit(Op::kAdd, D(t, 0x1), R(t), I(a));
    m.emit(Op::kIf, {}, Y(c));
    m.emit(Op::kMul, D(t, 0x2), R(t), I(a, sh::swz_rep(1)));
    m.emit(Op::kElse);
    m.emit(Op::kMov, D(t, 0x4), sh::neg(I(a, sh::swz_rep(2))));
    m.emit(Op::kEndIf);
    m.emit(Op::kElse);
    m.emit(Op::kMov, D(t, 0x8), I(a, sh::swz_rep(3)));
    m.emit(Op::kIf, {}, sh::rsrc(c, sh::swz_rep(2)));
    m.emit(Op::kMov, O(o), R(t, sh::swz(3, 2, 1, 0)));
    m.emit(Op::kRet);
    m.emit(Op::kEndIf);
    m.emit(Op::kEndIf);
    m.emit(Op::kMov, O(o), R(t));
    Env e;
    run_fs("fs if else ret", m, key_f32(), e);
}

void t_fs_loop() {
    // loop with a lane dependent trip count, break, continue
    sh::Module m;
    m.stage = sh::Stage::kFragment;
    const uint32_t a = m.input(sh::Sem::kGeneric, 0);
    const uint32_t o = m.output(sh::Sem::kColor, 0);
    const uint32_t t = m.temp(), n = m.temp(), c = m.temp();
    m.emit(Op::kMov, D(t), sh::msrc(m.imm_f(0, 0, 0, 0)));
    m.emit(Op::kMul, D(n, 0x1), sh::abs(I(a)), sh::msrc(m.imm_f(4, 4, 4, 4)));
    m.emit(Op::kF2I, D(n, 0x1), R(n));
    m.emit(Op::kMov, D(n, 0x2), sh::msrc(m.imm_u(0, 0, 0, 0)));
    m.emit(Op::kLoop);
    m.emit(Op::kIGe, D(c, 0x1), Y(n), X(n));
    m.emit(Op::kIf, {}, X(c));
    m.emit(Op::kBreak);
    m.emit(Op::kEndIf);
    m.emit(Op::kIAdd, D(n, 0x2), Y(n), sh::msrc(m.imm_u(1, 1, 1, 1)));
    m.emit(Op::kAnd, D(c, 0x2), Y(n), sh::msrc(m.imm_u(1, 1, 1, 1)));
    m.emit(Op::kIf, {}, Y(c));
    m.emit(Op::kCont);
    m.emit(Op::kEndIf);
    m.emit(Op::kAdd, D(t), R(t), I(a));
    m.emit(Op::kEndLoop);
    m.emit(Op::kI2F, D(t, 0x8), Y(n));
    m.emit(Op::kMov, O(o), R(t));
    Env e;
    run_fs("fs loop break cont", m, key_f32(), e);
}

void t_fs_discard() {
    sh::Module m;
    m.stage = sh::Stage::kFragment;
    const uint32_t a = m.input(sh::Sem::kGeneric, 0);
    const uint32_t o = m.output(sh::Sem::kColor, 0);
    const uint32_t c = m.temp();
    m.emit(Op::kSlt, D(c), I(a), sh::msrc(m.imm_f(0, 0.25f, 0, 0)));
    m.emit(Op::kIf, {}, Y(c));
    m.emit(Op::kKill, {}, X(c));
    m.emit(Op::kEndIf);
    m.emit(Op::kMov, O(o), I(a));
    Env e;
    FsOpts op;
    op.msf = 0xfff7; // an uncovered lane as well
    run_fs("fs discard in if", m, key_f32(), e, op);
    sh::Module m2;
    m2.stage = sh::Stage::kFragment;
    const uint32_t a2 = m2.input(sh::Sem::kGeneric, 0);
    const uint32_t o2 = m2.output(sh::Sem::kColor, 0);
    m2.emit(Op::kKill, {}, I(a2, sh::swz_rep(1)));
    m2.emit(Op::kMov, O(o2), I(a2));
    run_fs("fs discard top", m2, key_f32(), e);
}

void t_fs_uniforms() {
    sh::Module m;
    m.stage = sh::Stage::kFragment;
    m.cbuf(0, 4);
    m.cbuf(3, 8);
    const uint32_t a = m.input(sh::Sem::kGeneric, 0);
    const uint32_t o = m.output(sh::Sem::kColor, 0), o1 = m.output(sh::Sem::kColor, 1);
    const uint32_t t = m.temp(), ix = m.temp();
    m.emit(Op::kMad, D(t), I(a), sh::csrc(0, 1), sh::csrc(3, 2, sh::swz(3, 1, 2, 0)));
    // dynamic index into buffer 3, with out of range lanes
    m.emit(Op::kMul, D(ix, 0x1), I(a), sh::msrc(m.imm_f(6, 6, 6, 6)));
    m.emit(Op::kF2I, D(ix, 0x1), R(ix));
    sh::Src rel = sh::csrc(3, 1);
    rel.rel = ix, rel.rel_comp = 0;
    m.emit(Op::kAdd, O(o), R(t), rel);
    m.emit(Op::kMov, O(o1), rel);
    Env e;
    for (uint32_t i = 0; i < 16; ++i) e.cbuf[0].push_back(u(0.5f + float(i)));
    for (uint32_t i = 0; i < 32; ++i) e.cbuf[3].push_back(u(-3.0f + 0.25f * float(i)));
    run_fs("fs cbuf direct and relative", m, key_f32(2), e);
}

void t_fs_arrays() {
    sh::Module m;
    m.stage = sh::Stage::kFragment;
    const uint32_t a = m.input(sh::Sem::kGeneric, 0);
    const uint32_t o = m.output(sh::Sem::kColor, 0);
    const uint32_t arr = m.temp(4), ix = m.temp(), t = m.temp();
    m.array(arr, 4);
    for (uint32_t i = 0; i < 4; ++i) m.emit(Op::kMul, D(arr + i), I(a), sh::msrc(m.imm_f(float(i), 1.0f + float(i), -1, 2)));
    m.emit(Op::kMul, D(ix, 0x1), sh::abs(I(a)), sh::msrc(m.imm_f(3, 3, 3, 3)));
    m.emit(Op::kF2I, D(ix, 0x1), R(ix));
    sh::Dst d = D(arr, 0x2);
    d.rel = ix, d.rel_comp = 0;
    m.emit(Op::kMov, d, sh::msrc(m.imm_f(9, 9, 9, 9)));
    sh::Src s = R(arr + 1);
    s.rel = ix, s.rel_comp = 0;
    m.emit(Op::kMov, D(t), s);
    m.emit(Op::kAdd, O(o), R(t), R(arr + 2));
    Env e;
    run_fs("fs temp arrays", m, key_f32(), e);
}

void t_fs_tex() {
    struct Case {
        const char* name;
        Op op;
        sh::TexTarget target;
        int8_t off[3];
        float tol;
    };
    using T = sh::TexTarget;
    const Case cs[] = {
        {"tex 2d", Op::kTex, T::k2D, {0, 0, 0}, 0}, {"txb 2d", Op::kTxb, T::k2D, {0, 0, 0}, 0},
        {"txl 2d", Op::kTxl, T::k2D, {0, 0, 0}, 0}, {"txp 2d", Op::kTxp, T::k2D, {0, 0, 0}, 1e-5f},
        {"tex 2d offset", Op::kTex, T::k2D, {-3, 7, 0}, 0}, {"tex cube", Op::kTex, T::kCube, {0, 0, 0}, 0},
        {"txl cube", Op::kTxl, T::kCube, {0, 0, 0}, 0}, {"tex 3d", Op::kTex, T::k3D, {1, -1, 2}, 0},
        {"tex 2d array", Op::kTex, T::k2DArray, {0, 0, 0}, 0}, {"tex shadow 2d", Op::kTex, T::kShadow2D, {0, 0, 0}, 0},
        {"txl shadow cube array", Op::kTxl, T::kShadowCubeArray, {0, 0, 0}, 0},
        {"tex 1d array", Op::kTex, T::k1DArray, {0, 0, 0}, 0}, {"tex rect", Op::kTex, T::kRect, {0, 0, 0}, 0},
        {"txf 2d", Op::kTxf, T::k2D, {1, 2, 0}, 0}, {"txs 2d array", Op::kTxs, T::k2DArray, {0, 0, 0}, 0},
        {"txs 3d", Op::kTxs, T::k3D, {0, 0, 0}, 0},
    };
    for (const Case& c : cs) {
        sh::Module m;
        m.stage = sh::Stage::kFragment;
        m.sampler(2, c.target, c.op == Op::kTxf || c.op == Op::kTxs ? sh::TexRet::kInt : sh::TexRet::kFloat);
        const uint32_t a = m.input(sh::Sem::kGeneric, 0);
        const uint32_t b = m.input(sh::Sem::kGeneric, 1, sh::Interp::kFlat);
        const uint32_t o = m.output(sh::Sem::kColor, 0);
        const uint32_t t = m.temp(), crd = m.temp(), l = m.temp();
        m.emit(Op::kMov, D(crd), I(a));
        m.emit(Op::kMov, D(l), I(b));
        if (c.op == Op::kTxf || c.op == Op::kTxs) {
            m.emit(Op::kMul, D(crd), I(a), sh::msrc(m.imm_f(8, 8, 8, 8)));
            m.emit(Op::kF2I, D(crd), R(crd));
            m.emit(Op::kMul, D(l), sh::abs(I(b)), sh::msrc(m.imm_f(2, 2, 2, 2)));
            m.emit(Op::kF2I, D(l), R(l));
        }
        if (c.op == Op::kTxp) m.emit(Op::kAdd, D(crd, 0x8), sh::abs(I(a, sh::swz_rep(3))), sh::msrc(m.imm_f(1, 1, 1, 1)));
        const bool two = c.op == Op::kTxb || c.op == Op::kTxl || c.op == Op::kTxf;
        sh::Inst& in = m.emit(c.op, D(t, c.op == Op::kTxs ? 0xf : 0xd), c.op == Op::kTxs ? R(l) : R(crd), two ? R(l) : sh::Src{});
        in.unit = 2, in.target = c.target;
        for (int k = 0; k < 3; ++k) in.offset[k] = c.off[k];
        m.emit(Op::kMov, D(t, 0x2), sh::msrc(m.imm_f(0, 0, 0, 0)));
        m.emit(Op::kMov, O(o), R(t));
        Env e;
        FsOpts op;
        op.tol = c.tol > 0 ? c.tol : 1e-7f;
        op.is_float = c.op != Op::kTxf && c.op != Op::kTxs;
        run_fs((std::string("fs ") + c.name).c_str(), m, key_f32(), e, op);
    }
}

void t_fs_multi_rt() {
    sh::Module m;
    m.stage = sh::Stage::kFragment;
    const uint32_t a = m.input(sh::Sem::kGeneric, 0);
    const uint32_t o0 = m.output(sh::Sem::kColor, 0), o1 = m.output(sh::Sem::kColor, 1, 0x3),
                   o3 = m.output(sh::Sem::kColor, 3, 0x7);
    m.emit(Op::kMov, O(o0), I(a));
    m.emit(Op::kMul, O(o1, 0x3), I(a), I(a, sh::swz_rep(3)));
    m.emit(Op::kAdd, O(o3, 0x7), I(a), sh::msrc(m.imm_f(1, 2, 3, 4)));
    FsKey k;
    k.rt[0] = RtWrite::kF16, k.rt[1] = RtWrite::kF32, k.rt[2] = RtWrite::kF32, k.rt[3] = RtWrite::kF16;
    k.clamp_color = true;
    Env e;
    run_fs("fs multi rt f16 f32 clamp", m, k, e);
    sh::Module m2;
    m2.stage = sh::Stage::kFragment;
    m2.color0_all = true;
    const uint32_t a2 = m2.input(sh::Sem::kColor, 0);
    const uint32_t c2 = m2.output(sh::Sem::kColor, 0);
    m2.emit(Op::kMov, O(c2), I(a2, sh::swz(2, 1, 0, 3)));
    FsKey k2 = key_f32(3);
    k2.two_side = true;
    FsOpts op;
    op.back = 0x5a5a;
    run_fs("fs color0 all two side", m2, k2, e, op);
}

void t_fs_builtins() {
    sh::Module m;
    m.stage = sh::Stage::kFragment;
    const uint32_t fc = m.input(sh::Sem::kFragCoord, 0);
    const uint32_t ff = m.input(sh::Sem::kFrontFace, 0, sh::Interp::kSmooth, 0x1);
    const uint32_t pc = m.input(sh::Sem::kPointCoord, 0, sh::Interp::kSmooth, 0x3);
    const uint32_t o = m.output(sh::Sem::kColor, 0), z = m.output(sh::Sem::kDepth, 0, 0x1);
    const uint32_t t = m.temp();
    m.emit(Op::kMov, D(t), I(fc));
    m.emit(Op::kAdd, D(t, 0x3), R(t), I(pc));
    m.emit(Op::kAnd, D(t, 0x4), I(ff, sh::swz_rep(0)), sh::msrc(m.imm_f(5, 5, 5, 5)));
    m.emit(Op::kDdx, D(t, 0x8), R(t, sh::swz_rep(0)));
    m.emit(Op::kMov, O(o), R(t));
    m.emit(Op::kMul, O(z, 0x1), I(fc, sh::swz_rep(2)), sh::msrc(m.imm_f(0.5f, 0, 0, 0)));
    FsKey k = key_f32();
    k.is_points = true, k.point_coord_upper_left = true;
    Env e;
    e.fy_scale = -1.0f, e.fy_off = 8.0f;
    FsOpts op;
    op.back = 0x0ff0;
    run_fs("fs fragcoord face pointcoord depth ddx", m, k, e, op);
    sh::Module m2;
    m2.stage = sh::Stage::kFragment;
    const uint32_t a = m2.input(sh::Sem::kGeneric, 0);
    const uint32_t o2 = m2.output(sh::Sem::kColor, 0);
    m2.emit(Op::kDdy, O(o2), I(a));
    FsOpts op2;
    op2.want_scale = -1.0f; // the interpreter derives along hardware y, the shader along the flipped window y
    run_fs("fs ddy flipped", m2, key_f32(), e, op2);
}

void t_fs_idiv() {
    // signed and unsigned quotients and remainders, zero and large divisors
    sh::Module m;
    m.stage = sh::Stage::kFragment;
    const uint32_t a = m.input(sh::Sem::kGeneric, 0);
    const uint32_t b = m.input(sh::Sem::kGeneric, 1, sh::Interp::kFlat);
    uint32_t o[4];
    for (uint32_t i = 0; i < 4; ++i) o[i] = m.output(sh::Sem::kColor, uint8_t(i));
    const uint32_t n = m.temp(), d = m.temp();
    m.emit(Op::kMul, D(n), I(a), sh::msrc(m.imm_f(1000.0f, -70000.0f, 3e8f, 2e9f)));
    m.emit(Op::kF2I, D(n), R(n));
    m.emit(Op::kMul, D(d), I(b), sh::msrc(m.imm_f(7.0f, -3.0f, 0.75f, -1.5e9f)));
    m.emit(Op::kF2I, D(d), R(d));
    m.emit(Op::kIDiv, O(o[0]), R(n), R(d));
    m.emit(Op::kIMod, O(o[1]), R(n), R(d));
    m.emit(Op::kUDiv, O(o[2]), R(n), R(d, sh::swz(1, 3, 0, 2)));
    m.emit(Op::kUMod, O(o[3]), R(n), R(d, sh::swz(1, 3, 0, 2)));
    Env e;
    FsOpts op;
    op.is_float = false;
    run_fs("fs integer division", m, key_f32(4), e, op);
}

void t_fs_idiv_edges() {
    // per lane operands from a constant buffer indexed by the pixel: edge values, then random ones
    sh::Module m;
    m.stage = sh::Stage::kFragment;
    m.cbuf(0, 16);
    const uint32_t fc = m.input(sh::Sem::kFragCoord, 0);
    uint32_t o[4];
    for (uint32_t i = 0; i < 4; ++i) o[i] = m.output(sh::Sem::kColor, uint8_t(i));
    const uint32_t ix = m.temp(), v = m.temp();
    m.emit(Op::kMad, D(ix, 0x1), I(fc, sh::swz_rep(1)), sh::msrc(m.imm_f(8, 8, 8, 8)), I(fc, sh::swz_rep(0)));
    m.emit(Op::kF2I, D(ix, 0x1), R(ix));
    sh::Src rel = sh::csrc(0, 0);
    rel.rel = ix, rel.rel_comp = 0;
    m.emit(Op::kMov, D(v), rel);
    m.emit(Op::kUDiv, O(o[0]), X(v), Y(v));
    m.emit(Op::kUMod, O(o[1]), X(v), Y(v));
    m.emit(Op::kIDiv, O(o[2]), sh::rsrc(v, sh::swz_rep(2)), sh::rsrc(v, sh::swz_rep(3)));
    m.emit(Op::kIMod, O(o[3]), sh::rsrc(v, sh::swz_rep(2)), sh::rsrc(v, sh::swz_rep(3)));
    const uint32_t edge[] = {0, 1, 2, 3, 7, 0x7fffffffu, 0x80000000u, 0x80000001u, 0xfffffffeu, 0xffffffffu, 0x00ffffffu,
                             0x01000000u, 0x01000001u, 1000000007u, 65535, 65536};
    uint32_t seed = 12345;
    auto rnd = [&] {
        seed = seed * 1103515245u + 12345u;
        const uint32_t x = seed >> 8;
        seed = seed * 1103515245u + 12345u;
        return x << 16 ^ (seed >> 8);
    };
    for (int batch = 0; batch < 12; ++batch) {
        Env e;
        for (uint32_t l = 0; l < 16; ++l)
            for (uint32_t c = 0; c < 4; ++c) {
                uint32_t x;
                if (batch < 4) x = edge[(l * 5 + c * 3 + uint32_t(batch) * 7) % 16];
                else x = rnd() >> (rnd() % 32);
                e.cbuf[0].push_back(x);
            }
        FsOpts op;
        op.is_float = false;
        run_fs("fs integer division edges", m, key_f32(4), e, op);
    }
}

void t_fs_fail() {
    Env e;
    FsOpts op;
    op.expect_fail = true;
    sh::Module m2;
    m2.stage = sh::Stage::kFragment;
    m2.sampler(0, sh::TexTarget::k2D);
    const uint32_t a2 = m2.input(sh::Sem::kGeneric, 0);
    const uint32_t o2 = m2.output(sh::Sem::kColor, 0);
    sh::Inst& in = m2.emit(Op::kTxd, O(o2), I(a2), I(a2), I(a2));
    in.unit = 0, in.target = sh::TexTarget::k2D;
    run_fs("fs txd fails", m2, key_f32(), e, op);
}

void t_fs_pressure() {
    // many values live at once: four threads run out of registers, two must do
    sh::Module m;
    m.stage = sh::Stage::kFragment;
    const uint32_t a = m.input(sh::Sem::kGeneric, 0);
    const uint32_t o = m.output(sh::Sem::kColor, 0);
    const uint32_t n = 12, t = m.temp(n);
    for (uint32_t i = 0; i < n; ++i)
        m.emit(Op::kMul, D(t + i), I(a, sh::swz(i % 4, (i + 1) % 4, (i + 2) % 4, (i + 3) % 4)),
               sh::msrc(m.imm_f(float(i) + 1.5f, float(i) * 0.5f, -float(i), 0.25f + float(i))));
    const uint32_t acc = m.temp();
    m.emit(Op::kMov, D(acc), R(t));
    for (uint32_t i = 1; i < n; ++i) m.emit(Op::kMad, D(acc), R(acc), R(t + i, sh::swz(3, 2, 1, 0)), R(t + (i * 5) % n));
    m.emit(Op::kMov, O(o), R(acc));
    Env e;
    FsOpts op;
    op.tol = 1e-4f;
    run_fs("fs register pressure", m, key_f32(), e, op);
}

void t_fs_alpha_to_coverage() {
    sh::Module m;
    m.stage = sh::Stage::kFragment;
    const uint32_t a = m.input(sh::Sem::kGeneric, 0);
    const uint32_t o = m.output(sh::Sem::kColor, 0);
    m.emit(Op::kMov, O(o), I(a));
    FsKey k = key_f32();
    k.msaa = true, k.sample_alpha_to_coverage = true;
    Env e;
    run_fs("fs alpha to coverage", m, k, e);
}

void t_fs_cf_more() {
    // texture lookup under divergence, kill and ret inside a nested loop
    sh::Module m;
    m.stage = sh::Stage::kFragment;
    m.sampler(1, sh::TexTarget::k2D);
    const uint32_t a = m.input(sh::Sem::kGeneric, 0);
    const uint32_t o = m.output(sh::Sem::kColor, 0);
    const uint32_t t = m.temp(), c = m.temp(), i = m.temp(), j = m.temp();
    m.emit(Op::kMov, D(t), I(a));
    m.emit(Op::kSlt, D(c, 0x1), I(a), sh::msrc(m.imm_f(0.3f, 0, 0, 0)));
    m.emit(Op::kIf, {}, X(c));
    sh::Inst& tx = m.emit(Op::kTex, D(t, 0x7), I(a));
    tx.unit = 1, tx.target = sh::TexTarget::k2D;
    m.emit(Op::kEndIf);
    m.emit(Op::kMov, D(i, 0x1), sh::msrc(m.imm_u(0, 0, 0, 0)));
    m.emit(Op::kLoop);
    m.emit(Op::kIGe, D(c, 0x2), X(i), sh::msrc(m.imm_u(3, 3, 3, 3)));
    m.emit(Op::kIf, {}, Y(c));
    m.emit(Op::kBreak);
    m.emit(Op::kEndIf);
    m.emit(Op::kMov, D(j, 0x1), sh::msrc(m.imm_u(0, 0, 0, 0)));
    m.emit(Op::kLoop);
    m.emit(Op::kIGe, D(c, 0x4), X(j), X(i));
    m.emit(Op::kIf, {}, sh::rsrc(c, sh::swz_rep(2)));
    m.emit(Op::kBreak);
    m.emit(Op::kEndIf);
    m.emit(Op::kAdd, D(t, 0x8), R(t), sh::msrc(m.imm_f(0.25f, 0.25f, 0.25f, 0.25f)));
    m.emit(Op::kSgt, D(c, 0x8), R(t), sh::msrc(m.imm_f(2.0f, 2.0f, 2.0f, 2.0f)));
    m.emit(Op::kIf, {}, sh::rsrc(c, sh::swz_rep(3)));
    m.emit(Op::kMov, O(o), sh::msrc(m.imm_f(7, 7, 7, 7)));
    m.emit(Op::kRet);
    m.emit(Op::kEndIf);
    m.emit(Op::kKill, {}, sh::neg(I(a, sh::swz_rep(1))));
    m.emit(Op::kIAdd, D(j, 0x1), X(j), sh::msrc(m.imm_u(1, 1, 1, 1)));
    m.emit(Op::kEndLoop);
    m.emit(Op::kIAdd, D(i, 0x1), X(i), sh::msrc(m.imm_u(1, 1, 1, 1)));
    m.emit(Op::kEndLoop);
    m.emit(Op::kMov, O(o), R(t));
    Env e;
    run_fs("fs tex in if, nested loops with kill and ret", m, key_f32(), e);
}

void t_fs_8rt() {
    sh::Module m;
    m.stage = sh::Stage::kFragment;
    const uint32_t a = m.input(sh::Sem::kGeneric, 0);
    FsKey k;
    for (uint32_t i = 0; i < 8; ++i) {
        const uint32_t o = m.output(sh::Sem::kColor, uint8_t(i), uint8_t(i & 1 ? 0xf : 0x3));
        m.emit(Op::kMul, O(o, i & 1 ? 0xf : 0x3), I(a), sh::msrc(m.imm_f(float(i), 1, 2, 3)));
        k.rt[i] = i & 2 ? RtWrite::kF16 : RtWrite::kF32;
    }
    Env e;
    FsOpts op;
    op.only_ver = qpu::kVer71;
    run_fs("fs 8 render targets", m, k, e, op);
}

// ---- vertex shader tests

void t_vs_basic() {
    sh::Module m;
    m.stage = sh::Stage::kVertex;
    m.cbuf(0, 4);
    const uint32_t p = m.input(sh::Sem::kGeneric, 0);
    const uint32_t c = m.input(sh::Sem::kGeneric, 2, sh::Interp::kSmooth, 0x7);
    const uint32_t op = m.output(sh::Sem::kPosition, 0), oc = m.output(sh::Sem::kGeneric, 0), ps = m.output(sh::Sem::kPointSize, 0, 0x1);
    const uint32_t t = m.temp();
    // mat4 * position from the constant buffer
    m.emit(Op::kMul, D(t), sh::csrc(0, 0), I(p, sh::swz_rep(0)));
    m.emit(Op::kMad, D(t), sh::csrc(0, 1), I(p, sh::swz_rep(1)), R(t));
    m.emit(Op::kMad, D(t), sh::csrc(0, 2), I(p, sh::swz_rep(2)), R(t));
    m.emit(Op::kAdd, D(t), sh::csrc(0, 3), R(t));
    m.emit(Op::kMov, D(t, 0x8), sh::msrc(m.imm_f(0, 0, 0, 2.5f)));
    m.emit(Op::kMov, O(op), R(t));
    m.emit(Op::kMul, O(oc), I(c, sh::swz(2, 1, 0, 0)), I(p));
    m.emit(Op::kAdd, O(ps, 0x1), sh::abs(I(p, sh::swz_rep(3))), sh::msrc(m.imm_f(1, 1, 1, 1)));
    Env e;
    for (uint32_t i = 0; i < 16; ++i) e.cbuf[0].push_back(u(i % 5 == 0 ? 1.0f : 0.125f * float(i)));
    std::vector<VaryingSlot> vs;
    for (uint8_t c2 : {0, 1, 2, 3}) vs.push_back({sh::Sem::kGeneric, 0, c2, sh::Interp::kSmooth, false});
    vs.push_back({sh::Sem::kGeneric, 5, 0, sh::Interp::kSmooth, false}); // not written: 0
    VsKey k;
    k.varyings = vs.data(), k.num_varyings = uint32_t(vs.size()), k.point_size = true;
    k.attr_size[2] = 2; // the format has two components: z reads 0
    run_vs("vs transform varyings psiz", m, k, e);
}

void t_vs_builtins_cf() {
    sh::Module m;
    m.stage = sh::Stage::kVertex;
    const uint32_t vid = m.input(sh::Sem::kVertexId, 0, sh::Interp::kSmooth, 0x1);
    const uint32_t iid = m.input(sh::Sem::kInstanceId, 0, sh::Interp::kSmooth, 0x1);
    const uint32_t p = m.input(sh::Sem::kGeneric, 1);
    const uint32_t op = m.output(sh::Sem::kPosition, 0), o1 = m.output(sh::Sem::kGeneric, 3);
    const uint32_t t = m.temp(), c = m.temp(), q = m.temp();
    m.emit(Op::kIAdd, D(q, 0x1), I(vid, sh::swz_rep(0)), I(iid, sh::swz_rep(0)));
    m.emit(Op::kI2F, D(q, 0x1), R(q));
    m.emit(Op::kMov, D(t), I(p));
    m.emit(Op::kAnd, D(c, 0x1), I(vid, sh::swz_rep(0)), sh::msrc(m.imm_u(1, 1, 1, 1)));
    m.emit(Op::kIf, {}, X(c));
    m.emit(Op::kMul, D(t, 0x3), R(t), sh::msrc(m.imm_f(-1, 2, 0, 0)));
    m.emit(Op::kEndIf);
    m.emit(Op::kAdd, D(t, 0x8), sh::abs(R(t)), sh::msrc(m.imm_f(1, 1, 1, 1)));
    m.emit(Op::kMov, O(op), R(t));
    m.emit(Op::kMov, O(o1), R(q, sh::swz_rep(0)));
    Env e;
    std::vector<VaryingSlot> vs = {{sh::Sem::kGeneric, 3, 0, sh::Interp::kFlat, false}, {sh::Sem::kGeneric, 3, 2, sh::Interp::kSmooth, false}};
    VsKey k;
    k.varyings = vs.data(), k.num_varyings = uint32_t(vs.size());
    k.swap_rb = 1u << 1;
    run_vs("vs vid iid if bgra", m, k, e);
}

void t_vs_tex() {
    sh::Module m;
    m.stage = sh::Stage::kVertex;
    m.sampler(0, sh::TexTarget::k2D);
    const uint32_t p = m.input(sh::Sem::kGeneric, 0);
    const uint32_t op = m.output(sh::Sem::kPosition, 0);
    const uint32_t t = m.temp();
    sh::Inst& in = m.emit(Op::kTxl, D(t), I(p), I(p, sh::swz_rep(3)));
    in.unit = 0, in.target = sh::TexTarget::k2D;
    m.emit(Op::kMov, D(t, 0x8), sh::msrc(m.imm_f(3, 3, 3, 3)));
    m.emit(Op::kMov, O(op), R(t));
    Env e;
    VsKey k;
    run_vs("vs txl", m, k, e);
}

} // namespace

int main(int argc, char** argv) {
    for (int i = 1; i < argc; ++i)
        if (std::string(argv[i]) == "-v") verbose = true;
    t_fs_const();
    t_fs_varyings();
    t_fs_float_ops();
    t_fs_int_ops();
    t_fs_cf();
    t_fs_loop();
    t_fs_discard();
    t_fs_uniforms();
    t_fs_arrays();
    t_fs_tex();
    t_fs_multi_rt();
    t_fs_builtins();
    t_fs_idiv();
    t_fs_idiv_edges();
    t_fs_fail();
    t_fs_pressure();
    t_fs_cf_more();
    t_fs_alpha_to_coverage();
    t_fs_8rt();
    t_vs_basic();
    t_vs_builtins_cf();
    t_vs_tex();
    std::printf("%s: %d checks, %d failures\n", failures ? "FAIL" : "PASS", checks, failures);
    return failures ? 1 : 0;
}
