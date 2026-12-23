// Host tests for the intel-xe Gen12 shader compiler: differential execution against the IR interpreter on a
// simulated SIMD8 EU thread (tests/host/xe-cg-test/eusim.h), Mesa disassembly / validation of every program,
// register allocation invariants and fallback behaviour. The IR test modules are shared with tests/host/sm20-test.
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "core/pipe.h"
#include "core/shader/interp.h"
#include "drivers/intel-xe/eu/cg_int.h"
#include "eusim.h"
#include "hazard.h"
#include "mesa/brwcheck.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

namespace eu = fb::xe::eu;
namespace ir = gpu::shader;
using ir::File;
using ir::Interp;
using ir::Module;
using ir::Op;
using ir::Sem;
using ir::Stage;
using ir::TexTarget;
using eusim::F;
using eusim::U;

static int g_fail = 0, g_checks = 0;
#define CHECK(c, ...)                                                                                                  \
    do {                                                                                                               \
        ++g_checks;                                                                                                    \
        if (!(c)) {                                                                                                    \
            ++g_fail;                                                                                                  \
            std::printf("FAIL %s:%d: ", __FILE__, __LINE__);                                                         \
            std::printf(__VA_ARGS__);                                                                                  \
            std::printf("\n");                                                                                         \
        }                                                                                                              \
    } while (0)

// --- fake sampler shared by both sides ---
struct TexIn {
    int gather = -1; // component, -1 without gather
    bool lodq = false;
    float c[3] = {};
    int32_t ic[3] = {};
    uint32_t layer = 0;
    float ref = 0, lod = 0, bias = 0, dx[3] = {}, dy[3] = {};
    int32_t ilod = 0;
    int8_t off[3] = {}; // texels of the sampled levels
};

static void sample(unsigned unit, bool fetch, bool shadow, const TexIn& t, uint32_t out[4]) {
    if (fetch) {
        for (unsigned k = 0; k < 4; ++k)
            out[k] = uint32_t(t.ic[0]) * 3 + uint32_t(t.ic[1]) * 5 + uint32_t(t.ic[2]) * 7 + t.layer * 11 + uint32_t(t.ilod) * 13 + k + unit;
        return;
    }
    if (t.lodq) {
        out[0] = U(0.3f * std::fabs(t.dx[0]) + 0.2f * std::fabs(t.dy[1]) + float(unit)), out[1] = U(0.7f * std::fabs(t.dx[1]) + 0.1f * std::fabs(t.dy[2]));
        out[2] = out[3] = 0;
        return;
    }
    float g = 0;
    for (unsigned k = 0; k < 3; ++k) g += 0.11f * std::fabs(t.dx[k]) + 0.07f * std::fabs(t.dy[k]);
    const float base = 0.13f * t.c[2] + 0.5f * float(t.layer) + float(unit) + 0.3f * (t.lod + t.bias) + g;
    g += 5.3f * float(t.gather + 1);
    g += 0.4f * t.off[0] + 1.7f * t.off[1] + 2.9f * t.off[2];
    for (unsigned k = 0; k < 4; ++k) out[k] = U(0.37f * t.c[0] * float(k + 1) + 0.21f * t.c[1] * float(k + 2) + base + 0.05f * k);
    if (shadow) {
        const float r = t.ref + 0.03f * t.off[0] + 0.02f * t.off[1] - 0.25f * (t.c[0] + t.c[1] + t.c[2]) - 0.1f * float(t.layer);
        out[0] = U(r < 0 ? 0.0f : r > 1 ? 1.0f : r);
        out[1] = out[2] = 0, out[3] = U(1.0f);
        if (t.gather >= 0) // four compare results
            for (unsigned k = 0; k < 4; ++k) out[k] = U(r + 0.01f * k);
    }
}

static void normalize3(float* c) {
    float m = std::fmax(std::fabs(c[0]), std::fmax(std::fabs(c[1]), std::fabs(c[2])));
    for (unsigned k = 0; k < 3; ++k) c[k] = c[k] * (1.0f / m);
}

struct TInfo {
    unsigned nc;
    bool array, cube, shadow;
};
static TInfo tinfo(TexTarget t) {
    switch (t) {
    case TexTarget::k1D: return {1, false, false, false};
    case TexTarget::k2D:
    case TexTarget::kRect: return {2, false, false, false};
    case TexTarget::k3D: return {3, false, false, false};
    case TexTarget::kCube: return {3, false, true, false};
    case TexTarget::k1DArray: return {1, true, false, false};
    case TexTarget::k2DArray: return {2, true, false, false};
    case TexTarget::kCubeArray: return {3, true, true, false};
    case TexTarget::kShadow1D: return {1, false, false, true};
    case TexTarget::kShadow2D:
    case TexTarget::kShadowRect: return {2, false, false, true};
    case TexTarget::kShadowCube: return {3, false, true, true};
    case TexTarget::kShadow2DArray: return {2, true, false, true};
    }
    return {2, false, false, false};
}

static bool is_rect(TexTarget t) { return t == TexTarget::kRect || t == TexTarget::kShadowRect; }

static uint32_t layer_u16(float f) {
    if (!(f > 0)) return 0;
    const float r = std::nearbyint(f);
    return r > 65535.0f ? 65535 : uint32_t(r);
}

static void txs_value(uint32_t lod, uint32_t v[4]) {
    v[0] = 64u >> (lod & 7), v[1] = 32u >> (lod & 7), v[2] = 4, v[3] = 7;
}

// Per-lane implicit derivatives inside each 2x2 quad (lane = x + 2 y)
static void quad_derivs(TexIn* in, unsigned nlanes, unsigned nc) {
    for (unsigned q = 0; q < nlanes; q += 4)
        for (unsigned l = 0; l < 4; ++l)
            for (unsigned k = 0; k < nc; ++k)
                in[q + l].dx[k] = in[q + 1].c[k] - in[q].c[k], in[q + l].dy[k] = in[q + 2].c[k] - in[q].c[k];
}

// IR side
// Storage buffers of graphics programs by binding, the dwords of them
static std::vector<uint8_t> g_sbuf[32];
static uint32_t g_sbuf_reads = 0;
// Image unit u of graphics programs: R32_UINT texels with a row pitch
struct TestImage {
    static constexpr uint32_t kWidth = 13, kHeight = 11, kRow = 16;
    std::vector<uint32_t> texel;
};
static TestImage g_img[4];
static uint32_t g_store_msgs = 0;
// Stores, atomics and images; false: a load from a buffer
static bool ir_store(const ir::interp::MemReq& q) {
    if (q.op == Op::kLdG) return false;
    for (uint32_t l = 0; l < 4; ++l) {
        if (!(q.lanes >> l & 1)) continue;
        const uint32_t x = q.src[0]->v[0][l], y = q.src[0]->v[1][l];
        if (q.op == Op::kStG) {
            for (uint32_t c = 0; c < 4; ++c)
                if (q.mask >> c & 1 && uint64_t{x} + 4 * c + 4 <= g_sbuf[q.unit].size())
                    std::memcpy(g_sbuf[q.unit].data() + x + 4 * c, &q.src[1]->v[c][l], 4);
            continue;
        }
        uint32_t* p = nullptr;
        if (q.op == Op::kAtomG) p = uint64_t{x} + 4 <= g_sbuf[q.unit].size() ? reinterpret_cast<uint32_t*>(g_sbuf[q.unit].data() + x) : nullptr;
        else if (x < TestImage::kWidth && y < TestImage::kHeight) p = &g_img[q.unit].texel[y * TestImage::kRow + x];
        const uint32_t old = p ? *p : 0, v = q.src[1] ? q.src[1]->v[0][l] : 0;
        if (q.op == Op::kLdImg) {
            q.dst->v[0][l] = old, q.dst->v[1][l] = q.dst->v[2][l] = 0, q.dst->v[3][l] = 1;
        } else if (q.op == Op::kStImg) {
            if (p) *p = v;
        } else {
            if (p) *p = q.atom == ir::AtomOp::kAdd ? old + v : q.atom == ir::AtomOp::kXchg ? v : old == q.src[2]->v[0][l] ? v : old;
            q.dst->v[0][l] = old;
        }
    }
    return true;
}
static void ir_mem(void*, const ir::interp::MemReq& q) {
    if (ir_store(q)) return;
    for (uint32_t l = 0; l < 4; ++l)
        for (uint32_t c = 0; c < 4; ++c) {
            if (!(q.lanes >> l & 1) || !(q.mask >> c & 1)) continue;
            const uint32_t at = q.src[0]->v[0][l] + 4 * c;
            q.dst->v[c][l] = 0;
            if (uint64_t(q.src[0]->v[0][l]) + 4 * c + 4 <= g_sbuf[q.unit].size()) std::memcpy(&q.dst->v[c][l], g_sbuf[q.unit].data() + at, 4);
        }
}
// For the simulator, null without storage buffers
static eusim::Compute* storage(const Module& m, eusim::Compute& c) {
    for (const ir::StorageBuf& b : m.sbufs) c.raw[b.binding] = {g_sbuf[b.binding].data(), g_sbuf[b.binding].size()};
    for (const ir::Image& i : m.images) {
        eusim::Compute::Typed& t = c.typed[eu::kBtImage + i.unit];
        t.p = reinterpret_cast<uint8_t*>(g_img[i.unit].texel.data()), t.texels = g_img[i.unit].texel.size();
        t.bytes = 4, t.channels = 4;
        t.load = [](const uint8_t* p, uint32_t* v) { std::memcpy(v, p, 4), v[1] = v[2] = 0, v[3] = 1; };
        t.store = [](const uint32_t* v, uint8_t* p) { std::memcpy(p, v, 4); };
    }
    return m.sbufs.empty() && m.images.empty() ? nullptr : &c;
}
// What a program that stores starts from and what the interpreter left, around the run of the simulator
struct MemState {
    std::vector<uint8_t> buf[32];
    std::vector<uint32_t> img[4];
    void swap() {
        for (uint32_t b = 0; b < 32; ++b) buf[b].swap(g_sbuf[b]);
        for (uint32_t u = 0; u < 4; ++u) img[u].swap(g_img[u].texel);
    }
    static MemState now() {
        MemState s;
        for (uint32_t b = 0; b < 32; ++b) s.buf[b] = g_sbuf[b];
        for (uint32_t u = 0; u < 4; ++u) s.img[u] = g_img[u].texel;
        return s;
    }
    bool same() const {
        for (uint32_t b = 0; b < 32; ++b)
            if (buf[b] != g_sbuf[b]) return false;
        for (uint32_t u = 0; u < 4; ++u)
            if (img[u] != g_img[u].texel) return false;
        return true;
    }
};
static uint32_t image_word(const eu::PushRef& r, uint32_t c) {
    const uint32_t v[4] = {TestImage::kWidth, TestImage::kHeight, 1, TestImage::kRow};
    return r.vec4 >= 1 && r.vec4 <= eu::kMaxImageUnits ? v[c] : 0;
}

static void ir_tex(void*, const ir::interp::TexReq& q) {
    const TInfo ti = tinfo(q.target);
    if (q.op == Op::kTxs) {
        for (unsigned l = 0; l < 4; ++l) {
            uint32_t v[4];
            txs_value(q.src[0]->v[0][l], v);
            for (unsigned k = 0; k < 4; ++k) q.dst->v[k][l] = v[k];
        }
        return;
    }
    TexIn in[4];
    for (unsigned l = 0; l < 4; ++l) {
        TexIn& t = in[l];
        const auto* s0 = q.src[0];
        if (q.op == Op::kTxf) {
            for (unsigned k = 0; k < ti.nc; ++k) t.ic[k] = int32_t(s0->v[k][l]);
            if (ti.array) t.layer = s0->v[ti.nc][l];
            t.ilod = int32_t(q.src[1]->v[0][l]);
            for (unsigned k = 0; q.offset && k < ti.nc; ++k) t.ic[k] += q.offset[k];
            continue;
        }
        const float rw = q.op == Op::kTxp ? 1.0f / F(s0->v[3][l]) : 1.0f;
        for (unsigned k = 0; k < ti.nc; ++k) t.c[k] = q.op == Op::kTxp ? F(s0->v[k][l]) * rw : F(s0->v[k][l]);
        if (ti.array) t.layer = layer_u16(F(s0->v[ti.nc][l]));
        if (ti.shadow) {
            const unsigned rc = ti.nc + ti.array;
            t.ref = q.op == Op::kTxp ? F(s0->v[rc][l]) * rw : F(s0->v[rc][l]);
        }
        if (q.op == Op::kTg4) t.gather = ti.shadow ? 0 : int(q.src[1]->v[0][l]);
        t.lodq = q.op == Op::kLodq;
        if (q.op == Op::kTxl) t.lod = F(q.src[1]->v[0][l]);
        if (q.op == Op::kTxb && q.quad) t.bias = F(q.src[1]->v[0][l]);
        if (q.op == Op::kTxb && !q.quad) t.lod = F(q.src[1]->v[0][l]);
        if (q.op == Op::kTxd && ti.cube) { // explicit level of the gradients on the selected face
            const double p[3] = {F(s0->v[0][l]), F(s0->v[1][l]), F(s0->v[2][l])};
            const unsigned m = std::fabs(p[2]) >= std::max(std::fabs(p[0]), std::fabs(p[1])) ? 2
                               : std::fabs(p[1]) >= std::max(std::fabs(p[0]), std::fabs(p[2])) ? 1 : 0;
            double best = 0;
            for (unsigned s = 1; s < 3; ++s) {
                double sum = 0;
                for (unsigned k = 0; k < 3; ++k) {
                    if (k == m) continue;
                    const double e = (F(q.src[s]->v[k][l]) * p[m] - p[k] * F(q.src[s]->v[m][l])) / (p[m] * p[m]) * 32;
                    sum += e * e;
                }
                best = std::max(best, sum);
            }
            t.lod = float(0.5 * std::log2(best));
        } else if (q.op == Op::kTxd)
            for (unsigned k = 0; k < ti.nc; ++k) t.dx[k] = F(q.src[1]->v[k][l]), t.dy[k] = F(q.src[2]->v[k][l]);
        if (ti.cube) normalize3(t.c);
        for (unsigned k = 0; q.offset && k < ti.nc; ++k) is_rect(q.target) ? void(t.c[k] += q.offset[k]) : void(t.off[k] = q.offset[k]);
    }
    if (q.quad && (q.op == Op::kTex || q.op == Op::kTxb || q.op == Op::kTxp || q.op == Op::kLodq)) quad_derivs(in, 4, ti.nc);
    for (unsigned l = 0; l < 4; ++l) {
        uint32_t o[4];
        sample(q.unit, q.op == Op::kTxf, ti.shadow, in[l], o);
        for (unsigned k = 0; k < 4; ++k) q.dst->v[k][l] = o[k];
    }
}

// HW side: decodes the sampler payloads the compiler builds (stage.cc tex())
static uint32_t g_cubes[2]; // lanes of cube samples checked, SIMD8 and SIMD16
struct HwTexCtx {
    const Module* m = nullptr;
    bool fs = false;
    uint32_t rect = 0; // units the program wants sampled with coordinates in texels
};
static HwTexCtx g_hw;

static void hw_tex(const eusim::TexMsg& t, uint32_t out[4][16]) {
    TexTarget tt = TexTarget::k2D;
    for (const ir::Sampler& s : g_hw.m->samplers)
        if (s.unit == t.bti - eu::kBtTex) tt = s.target;
    const TInfo ti = tinfo(tt);
    const unsigned ncoord = ti.nc + ti.array;
    const bool stateless = t.type == 7 || t.type == 10; // ld, resinfo
    CHECK(stateless ? !t.sampler : t.bti == eu::kBtTex + t.sampler, "hw_tex: binding table index %u for sampler %u", t.bti, t.sampler);
    if (t.type == 10) {
        for (unsigned l = 0; l < t.simd; ++l) {
            uint32_t v[4];
            txs_value(t.param[0][l], v);
            for (unsigned c = 0; c < 4; ++c) out[c][l] = v[c];
        }
        return;
    }
    TexIn in[16];
    CHECK(!((t.type == 8 ? t.dw2 & ~0x30000u : t.dw2) >> 12) && !(stateless && t.dw2) && !(is_rect(tt) && (t.dw2 & 0xfff)), "hw_tex: header dword 2 %x", t.dw2);
    for (unsigned l = 0; l < t.simd; ++l) {
        TexIn& x = in[l];
        for (unsigned k = 0; k < 3; ++k) x.off[k] = int8_t(int8_t((t.dw2 >> (8 - 4 * k) & 0xf) << 4) >> 4);
        unsigned k = 0;
        auto p = [&](unsigned i) { return t.param[i][l]; };
        if (t.type == 7) { // ld: u, v, lod, r
            const int32_t u = int32_t(p(0)), v = int32_t(p(1)), lod = int32_t(p(2));
            const int32_t r = t.n > 3 ? int32_t(p(3)) : 0;
            x.ic[0] = u, x.ilod = lod;
            if (ti.array && ti.nc == 1) x.layer = uint32_t(v);
            else if (ti.nc >= 2) x.ic[1] = v;
            if (ti.array && ti.nc == 2) x.layer = uint32_t(r);
            else if (ti.nc == 3) x.ic[2] = r;
            continue;
        }
        float coord[4] = {};
        const bool shadow = t.type == 3 || t.type == 5 || t.type == 6 || t.type == 20 || t.type == 16;
        if (t.type == 8 || t.type == 16) x.gather = int(t.dw2 >> 16 & 3);
        x.lodq = t.type == 9;
        CHECK(t.type != 16 || !x.gather, "hw_tex: gather4_c of a component");
        if (shadow) x.ref = F(p(k++));
        if (t.type == 1 || t.type == 5) x.bias = F(p(k++));
        if (t.type == 2 || t.type == 6) x.lod = F(p(k++));
        CHECK(!ti.cube || (t.type != 4 && t.type != 20), "hw_tex: cube gradients");
        if (t.type == 4 || t.type == 20) {
            for (unsigned c = 0; c < ncoord; ++c) {
                coord[c] = F(p(k++));
                if (c < ti.nc) x.dx[c] = F(p(k++)), x.dy[c] = F(p(k++));
            }
        } else {
            for (unsigned c = 0; c < ncoord; ++c) coord[c] = F(p(k++));
        }
        CHECK(k == t.n, "hw_tex: message length %u, decoded %u", t.n, k);
        for (unsigned c = 0; c < ti.nc; ++c) x.c[c] = coord[c];
        const bool rect = is_rect(tt);
        CHECK(stateless || rect == (g_hw.rect >> t.sampler & 1), "hw_tex: rect_mask %x, sampler %u", g_hw.rect, t.sampler);
        if (ti.array) x.layer = layer_u16(coord[ti.nc]);
        if (ti.cube && (t.lanes >> l & 1)) { // used as sent: the compiler has to scale it
            const float big = std::fmax(std::fabs(x.c[0]), std::fmax(std::fabs(x.c[1]), std::fabs(x.c[2])));
            CHECK(std::fabs(big - 1.0f) < 1e-6f, "cube coordinate (%g %g %g) not scaled to 1", x.c[0], x.c[1], x.c[2]);
            ++g_cubes[t.simd / 16];
        }
    }
    if (g_hw.fs && (t.type == 0 || t.type == 1 || t.type == 3 || t.type == 5 || t.type == 9)) quad_derivs(in, t.simd, ti.nc);
    for (unsigned l = 0; l < t.simd; ++l) {
        uint32_t o[4];
        sample(t.bti - eu::kBtTex, t.type == 7, ti.shadow, in[l], o);
        for (unsigned c = 0; c < 4; ++c) out[c][l] = o[c];
    }
}

// --- differential runner ---
struct Rng {
    uint64_t s;
    uint32_t next() {
        s ^= s << 13, s ^= s >> 7, s ^= s << 17;
        return uint32_t(s);
    }
    float f(float lo, float hi) { return lo + (hi - lo) * float(next() & 0xffffff) / float(0x1000000); }
};

struct Inputs {
    // per input / component / lane raw IR values (one quad)
    std::vector<uint32_t> v;
    float inv_w[4] = {1, 1, 1, 1};
};

static bool close_bits(uint32_t a, uint32_t b, float rel, bool exact) {
    if (a == b) return true;
    const float x = F(a), y = F(b);
    if (exact || !std::isfinite(x) || !std::isfinite(y)) return false;
    return std::fabs(x - y) <= rel * std::fmax(1.0f, std::fmax(std::fabs(x), std::fabs(y)));
}

// Samples covered by an alpha value, by the thresholds the compiler documents
static uint32_t alpha_samples(float a) {
    const float v = a != a ? 0.0f : a < 0 ? 0.0f : a > 1 ? 1.0f : a;
    uint32_t mask = 0;
    for (uint32_t i = 0; i < 16; ++i) {
        const uint32_t r = (i & 1) << 3 | (i & 2) << 1 | (i & 4) >> 1 | i >> 3;
        if (v * 16 + 0.5f >= float(r + 1)) mask |= 1u << i;
    }
    return mask;
}

struct RunOpts {
    eu::CgOptions cg;
    float rel = 2e-4f;
    bool exact = false; // integer results
    uint32_t lanes = 0xff;
    uint32_t lit = 0xffff; // pixels of the lanes that are no helpers
    bool quiet = false;
    bool expect_fail = false; // compile must fall back to software
    const Module* hw = nullptr; // compiled in place of the module that the interpreter runs
};

using Gen = void (*)(Rng&, const Module&, Inputs&);

static void gen_default(Rng& r, const Module& m, Inputs& in) {
    in.v.assign(m.inputs.size() * 16, 0);
    for (size_t i = 0; i < m.inputs.size(); ++i)
        for (unsigned c = 0; c < 4; ++c)
            for (unsigned l = 0; l < 4; ++l) {
                uint32_t& x = in.v[(i * 4 + c) * 4 + l];
                switch (m.inputs[i].sem) {
                case Sem::kVertexId:
                case Sem::kInstanceId: x = r.next() & 0xffff; break;
                case Sem::kFrontFace: x = (r.next() & 1) ? ~0u : 0u; break;
                default: x = U(r.f(-2.0f, 2.0f)); break;
                }
            }
    for (unsigned l = 0; l < 4; ++l) in.inv_w[l] = r.f(0.25f, 2.0f);
}

static unsigned g_validated = 0, g_programs = 0, g_insts = 0, g_hazard_checked = 0;

// Mesa disassembly + validation of an encoded program; returns false (and prints) on a validator error.
static bool mesa_validate(const char* name, const std::vector<uint32_t>& code) {
    std::vector<char> err(1 << 16);
    const int ok = brwcheck_validate(code.data(), code.size() * 4, err.data(), err.size());
    if (ok != 1) {
        std::vector<char> txt(1 << 20);
        brwcheck_disasm(code.data(), code.size() * 4, txt.data(), txt.size());
        std::printf("%s: Mesa validation failed\n%s\n%s", name, err.data(), txt.data());
        return false;
    }
    ++g_validated;
    return true;
}

static const char* sem_name(Sem s) {
    static const char* const k[] = {"generic", "position", "color", "backcolor", "texcoord", "fog", "psize",
                                    "clipdist", "fragcoord", "frontface", "pointcoord", "depth", "vertexid", "instanceid",
                                    "localid", "groupid", "numgroups", "globalid", "localindex", "primitiveid", "layer", "color1",
                                    "invocationid", "sampleid", "sampleposition", "samplemask", "viewport", "culldist", "patch", "outer", "inner", "tesscoord", "patchvertices"};
    return k[unsigned(s)];
}

// Expected results of the interpolation ops for the quad in flight
struct InterpCtx {
    const Module* m = nullptr;
    std::function<void(bool np, uint32_t lane, int dx, int dy, float out[2])> bary;
    std::vector<float> coef; // per input and component: dx, dy, a0
    std::vector<uint8_t> flat;
    const float (*pos)[2] = nullptr;
    uint32_t samples = 1, quad = 0;
    int cent[16][2] = {};
    float yscale = 1;
};
static void ir_interp(void* user, Op op, uint32_t input, const ir::interp::Reg* at, ir::interp::Reg* dst) {
    const InterpCtx& x = *static_cast<InterpCtx*>(user);
    if (x.flat[input]) return;
    const ir::Io& io = x.m->inputs[input];
    for (uint32_t l = 0; l < 4; ++l) {
        const uint32_t lane = x.quad * 4 + l;
        int d[2] = {};
        if (op == Op::kInterpC) {
            d[0] = x.cent[lane][0], d[1] = x.cent[lane][1];
        } else if (op == Op::kInterpS) {
            if (x.samples == 1) return; // the value of the input
            for (uint32_t k = 0; k < 2; ++k) d[k] = int(x.pos[at->v[0][l] & (x.samples - 1)][k] * 16) - 8;
        } else {
            for (uint32_t k = 0; k < 2; ++k) {
                const float v = F(at->v[k][l]) * 16.0f * (k ? x.yscale : 1.0f);
                d[k] = int(std::fmax(std::fmin(v, 7.0f), -8.0f));
            }
        }
        float b[2];
        x.bary(io.interp == ir::Interp::kNoPerspective, lane, d[0], d[1], b);
        for (uint32_t c = 0; c < 4; ++c) {
            const float* k = &x.coef[(input * 4 + c) * 3];
            dst->v[c][l] = U(eusim::Machine::mad(eusim::Machine::mad(k[2], b[1], k[1]), b[0], k[0]));
        }
    }
}

// The eight distances the hardware tests: clip distance n at n, cull distances in the remaining ones
static bool check_dists(const char* name, const Module& m, const eu::Program& p, const std::function<uint32_t(uint32_t, uint32_t)>& want,
                        const uint32_t* vertex, const RunOpts& o) {
    std::vector<uint32_t> cull, hw;
    bool ok = true;
    uint32_t clip = 0;
    for (uint32_t i = 0; i < m.outputs.size(); ++i)
        for (uint32_t c = 0; c < 4; ++c) {
            const ir::Io& io = m.outputs[i];
            if (!(io.mask >> c & 1)) continue;
            if (io.sem == Sem::kCullDist) cull.push_back(want(i, c));
            if (io.sem != Sem::kClipDist) continue;
            clip |= 1u << (io.index * 4 + c);
            if (m.code.size()) ok &= close_bits(want(i, c), vertex[8 + io.index * 4 + c], o.rel, o.exact);
        }
    for (uint32_t k = 0; k < 8; ++k)
        if (p.cull_mask >> k & 1) hw.push_back(vertex[8 + k]);
    ok &= clip == p.clip_mask && hw.size() == cull.size();
    for (const uint32_t w : cull) {
        auto it = std::find_if(hw.begin(), hw.end(), [&](uint32_t h) { return close_bits(w, h, o.rel, o.exact); });
        ok &= it != hw.end();
        if (it != hw.end()) hw.erase(it);
    }
    CHECK(ok, "%s: clip or cull distances in VUE slots 2 and 3", name);
    return ok;
}

static bool g_optimize = true;
static uint32_t g_max_grfs = 0, g_spilled = 0; // register limit for all runs; programs that spilled

// Runs one dispatch width of module m through the IR interpreter and through the compiler + EU simulator; compares outputs.
static bool diff_width(const char* name, const Module& m, Gen gen, unsigned trials, const RunOpts& o,
                       const std::vector<uint8_t>* cbufs, eu::Program* out_prog, const uint32_t simd) {
    const char* err = nullptr;
    if (!ir::validate(m, &err)) {
        CHECK(false, "%s: invalid module: %s", name, err);
        return false;
    }
    eu::Program prog;
    gpu::Vec<eu::Inst> list;
    eu::CgOptions cg = o.cg;
    cg.optimize = g_optimize;
    if (g_max_grfs) cg.max_grfs = g_max_grfs;
    err = eu::cg::compile_width(o.hw ? *o.hw : m, cg, simd, prog, &list);
    if (o.expect_fail) {
        CHECK(err, "%s: compile expected to fall back to software", name);
        if (!o.quiet && !g_max_grfs && g_optimize) std::printf("  %-28s falls back: %s\n", name, err ? err : "-");
        return err != nullptr;
    }
    if (err) {
        CHECK(false, "%s: compile failed: %s", name, err);
        return false;
    }
    ++g_programs, g_insts += prog.insts, g_spilled += prog.spilled != 0;
    std::vector<uint32_t> code(prog.code.begin(), prog.code.end());
    bool ok = mesa_validate(name, code);
    CHECK(ok, "%s: Mesa validator", name);
    if (getenv("XE_CG_DUMP") && !std::strcmp(getenv("XE_CG_DUMP"), name)) {
        std::vector<char> txt(1 << 20);
        brwcheck_disasm(code.data(), code.size() * 4, txt.data(), txt.size());
        std::printf("--- %s\n%s", name, txt.data());
    }
    std::vector<eu::Inst> insts(list.begin(), list.end());
    bool loops = false;
    for (const eu::Inst& i : list) loops |= i.op == eu::Op::kWhile;
    if (!loops) {
        // SWSB hazards along program order: a real execution path without loops (an unconditional WHILE
        // is only passed after every channel left through BREAK, which the linear model cannot follow)
        ++g_hazard_checked;
        std::string why;
        const bool hz = hazard_check(list, why);
        CHECK(hz, "%s: SWSB hazard: %s", name, why.c_str());
        if (!hz && getenv("XE_CG_HAZARD")) {
            for (size_t k = 0; k < list.size(); ++k) {
                uint64_t q[2];
                char t[256] = "do";
                if (list[k].op != eu::Op::kDo && eu::encode(list[k], q, nullptr)) brwcheck_disasm_one(q, 16, t, sizeof(t));
                for (char* e = t + std::strlen(t); e > t && (e[-1] == '\n'); --e) e[-1] = 0;
                std::printf("%4zu: %s\n", k, t);
            }
        }
        ok = ok && hz;
    }

    ir::interp::Program* ip = ir::interp::create(m);
    ir::interp::Machine im;
    CHECK(ip && im.bind(ip), "%s: interp bind", name);
    if (!ip) return false;
    im.set_tex(ir_tex, nullptr);
    im.set_mem(ir_mem, nullptr);
    const bool fp = m.stage == Stage::kFragment;
    g_hw.m = &m, g_hw.fs = fp;
    Rng rng{0x9e3779b97f4a7c15ull ^ uint64_t(std::strlen(name)) * 0x100000001b3ull};

    // constant buffer bytes (declared size, zero padded)
    std::vector<std::vector<uint8_t>> cb(m.cbufs.size());
    for (size_t b = 0; b < m.cbufs.size(); ++b) {
        cb[b].assign(m.cbufs[b].vec4s * 16, 0);
        if (cbufs && cbufs[b].size()) std::memcpy(cb[b].data(), cbufs[b].data(), std::min(cb[b].size(), cbufs[b].size()));
        im.set_cbuf(m.cbufs[b].binding, cb[b].data(), cb[b].size());
    }
    auto cb_word = [&](uint16_t binding, uint32_t vec4, uint32_t c) -> uint32_t {
        for (size_t b = 0; b < m.cbufs.size(); ++b)
            if (m.cbufs[b].binding == binding && (vec4 * 4 + c) * 4 + 4 <= cb[b].size()) {
                uint32_t v;
                std::memcpy(&v, cb[b].data() + (vec4 * 4 + c) * 4, 4);
                return v;
            }
        return 0;
    };

    const uint32_t N = simd, W = simd / 8;
    const uint32_t lanes = N == 16 ? o.lanes | (o.lanes ^ (o.lanes == 0xff ? 0 : 0x5a)) << 8 : o.lanes;
    for (unsigned trial = 0; trial < trials && ok; ++trial) {
        Inputs q[4];
        for (uint32_t k = 0; k < N / 4; ++k) gen(rng, m, q[k]);
        const uint32_t ni = uint32_t(m.inputs.size());
        // IR values per input, component, SIMD8 lane
        std::vector<uint32_t> val(ni * 4 * N);
        auto V = [&](uint32_t i, uint32_t c, uint32_t l) -> uint32_t& { return val[(i * 4 + c) * N + l]; };
        for (uint32_t i = 0; i < ni; ++i)
            for (uint32_t c = 0; c < 4; ++c)
                for (uint32_t l = 0; l < N; ++l) V(i, c, l) = q[l / 4].v[(i * 4 + c) * 4 + l % 4];

        InterpCtx ic;
        ic.m = &m, ic.pos = o.cg.sample_pos, ic.samples = o.cg.samples, ic.coef.assign(ni * 12, 0), ic.flat.assign(ni, 0);
        eusim::Machine sm;
        eusim::Compute mem;
        bool stores = false;
        for (const ir::StorageBuf& b : m.sbufs) stores |= b.writes;
        for (const ir::Image& i : m.images) stores |= i.writes;
        CHECK(prog.stores == (stores && fp), "%s: stores", name);
        MemState hw = MemState::now(); // storage() points to the copy
        hw.swap(), sm.cs = storage(m, mem), hw.swap();
        // pixels outside the primitive run, too, and must not store
        sm.dispatch = stores && fp ? (1u << N) - 1 : lanes, sm.simd = N, sm.omask = prog.sample_mask;
        for (uint16_t& f : sm.flag) f = uint16_t(rng.next());
        sm.tex = hw_tex, g_hw.rect = prog.rect_mask;
        for (uint32_t l = 0; l < 8; ++l) sm.set(0, l, 0x55aa0000u + l); // header
        sm.set(0, 3, 0xabcd0005u), sm.set(0, 5, eusim::Machine::kScratchAt | 0x2au);
        sm.scratch.assign(prog.scratch, 0xcc);
        const float fc_scale = (trial & 1) ? -1.0f : 1.0f, fc_off = (trial & 1) ? 480.0f : 0.0f;
        const uint32_t vid_base = (trial & 2) ? 1000 : 0;
        // push constants
        const uint32_t push_base = fp ? prog.grf_start : 2;
        for (size_t k = 0; k < prog.push.size(); ++k) {
            const eu::PushRef& r = prog.push[k];
            for (uint32_t c = 0; c < 4; ++c) {
                uint32_t w = 0;
                if (r.binding == eu::kDriverCb) {
                    if (r.vec4) w = image_word(r, c);
                    else if (fp) w = c == 0 ? U(fc_scale) : c == 1 ? U(fc_off) : 0;
                    else w = c == 0 ? vid_base : 0;
                } else {
                    w = cb_word(r.binding, r.vec4, c);
                }
                sm.wr32(uint32_t(push_base + k / 2) * 32 + uint32_t(k % 2) * 16 + c * 4, w);
            }
        }
        for (size_t k = 0; k < prog.pull.size(); ++k)
            for (size_t b = 0; b < m.cbufs.size(); ++b)
                if (m.cbufs[b].binding == prog.pull[k]) sm.buf[k] = cb[b];

        float bx[16], by[16], slope[8]; // of the barycentrics, read while the program runs
        if (!fp) {
            for (uint32_t l = 0; l < N; ++l) sm.set(1, l, 0x100 + l); // URB handles
            const uint32_t base = 2 + prog.push_regs;
            uint32_t slot = 0;
            for (uint32_t i = 0; i < ni; ++i)
                if (m.inputs[i].sem == Sem::kGeneric) {
                    for (uint32_t c = 0; c < 4; ++c)
                        for (uint32_t l = 0; l < N; ++l) sm.set(base + 4 * slot + c, l, V(i, c, l));
                    ++slot;
                }
            for (uint32_t i = 0; i < ni; ++i) {
                const Sem s = m.inputs[i].sem;
                if (s != Sem::kVertexId && s != Sem::kInstanceId) continue;
                for (uint32_t l = 0; l < N; ++l) {
                    const uint32_t v = V(i, 0, l);
                    for (uint32_t c = 0; c < 4; ++c) V(i, c, l) = v;
                    sm.set(base + 4 * slot + (s == Sem::kVertexId ? 2 : 3), l, s == Sem::kVertexId ? v - vid_base : v);
                }
            }
        } else {
            // g1: back facing bit, subspan origins, dispatch mask
            bool front = true;
            for (uint32_t i = 0; i < ni; ++i)
                if (m.inputs[i].sem == Sem::kFrontFace) front = V(i, 0, 0) != 0;
            const uint16_t ssx[4] = {100, 102, 200, 36}, ssy[4] = {50, 50, 8, 70};
            const uint32_t layer = rng.next() & 0x7ff;
            const uint32_t info = (front ? 0 : 1u << 15) | layer << 16 | (rng.next() & 0xf8000000u), view = info >> 27 & 15;
            sm.wr32(32 + 4, info);
            for (uint32_t k = 0; k < N / 4; ++k) sm.wr32(32 + 8 + 4 * k, uint32_t(ssy[k]) << 16 | ssx[k]);
            sm.wr32(32 + 28, lanes & o.lit);
            float depth[16], wv[16];
            for (float& x : slope) x = rng.f(-0.02f, 0.02f);
            ic.bary = sm.bary = [&](bool np, uint32_t l, int dx, int dy, float* out) { // np: other values
                const float* k = slope + np * 4;
                out[0] = bx[l] * (np ? 0.5f : 1.0f) + k[0] * float(dx) + k[1] * float(dy);
                out[1] = by[l] * (np ? 0.5f : 1.0f) + k[2] * float(dx) + k[3] * float(dy);
            };
            ic.yscale = fc_scale;
            uint32_t sid[16], cover[16];
            int spos[16][2] = {};
            for (uint32_t l = 0; l < N; ++l) {
                sid[l] = l % 4 ? sid[l - 1] : rng.next() % o.cg.samples;
                cover[l] = rng.next() & ((2u << (o.cg.samples - 1)) - 1);
                if (o.cg.samples > 1) cover[l] |= 1u << sid[l];
                for (uint32_t k = 0; k < 2; ++k) {
                    if (prog.per_sample) spos[l][k] = int(o.cg.sample_pos[sid[l]][k] * 16) - 8;
                    ic.cent[l][k] = int(rng.next() & 15) - 8;
                }
                const uint32_t shift = l / 4 % 2 * 4; // sample ids from g1.0 on
                if (l % 4 == 0) sm.g[32 + l / 8] = uint8_t((sm.g[32 + l / 8] & ~(15u << shift)) | sid[l] << shift);
            }
            for (uint32_t l = 0; l < N; ++l)
                bx[l] = rng.f(0.0f, 1.0f), by[l] = rng.f(0.0f, 1.0f), depth[l] = rng.f(0.0f, 1.0f), wv[l] = rng.f(0.5f, 4.0f);
            for (uint32_t b = 0; b < 6; ++b) {
                if (!(prog.bary_mask >> b & 1)) continue;
                // barycentric register pairs follow g1 in mode order
                uint32_t reg = 2;
                for (uint32_t x = 0; x < b; ++x) reg += (prog.bary_mask >> x & 1) * 2 * W;
                for (uint32_t l = 0; l < N; ++l) {
                    const int* d = b % 3 == 1 ? ic.cent[l] : spos[l];
                    float v[2];
                    sm.bary(b >= 3, l, b % 3 ? d[0] : 0, b % 3 ? d[1] : 0, v);
                    sm.set(reg + l / 8 * 2, l % 8, U(v[0])), sm.set(reg + l / 8 * 2 + 1, l % 8, U(v[1]));
                }
            }
            uint32_t next = 2 + 2 * W * uint32_t(__builtin_popcount(prog.bary_mask));
            if (prog.src_depth) {
                for (uint32_t l = 0; l < N; ++l) sm.set(next, l, U(depth[l]));
                next += W;
            }
            if (prog.src_w) {
                for (uint32_t l = 0; l < N; ++l) sm.set(next, l, U(wv[l]));
                next += W;
            }
            if (prog.pos_offset) {
                for (uint32_t l = 0; l < N; ++l)
                    for (uint32_t k = 0; k < 2; ++k) sm.g[next * 32 + 2 * l + k] = uint8_t(spos[l][k] + 8);
                ++next;
            }
            if (prog.sample_mask_in) {
                for (uint32_t l = 0; l < N; ++l) sm.set(next, l, cover[l]);
                next += W;
            }
            CHECK(next == prog.grf_start, "%s: FS payload size %u vs grf_start %u", name, next, prog.grf_start);
            const uint32_t setup = prog.grf_start + prog.push_regs;
            for (uint32_t i = 0; i < ni; ++i) {
                const ir::Io& io = m.inputs[i];
                if (io.sem == Sem::kFragCoord) {
                    for (uint32_t l = 0; l < N; ++l) {
                        const float x = float(ssx[l / 4] + (l & 1)) + float(spos[l][0] + 8) / 16, y = float(ssy[l / 4] + ((l >> 1) & 1)) + float(spos[l][1] + 8) / 16;
                        V(i, 0, l) = U(x), V(i, 1, l) = U(eusim::Machine::mad(fc_off, y, fc_scale));
                        V(i, 2, l) = U(depth[l]), V(i, 3, l) = U(1.0f / wv[l]);
                    }
                    continue;
                }
                if (io.sem == Sem::kSampleId || io.sem == Sem::kSamplePos || io.sem == Sem::kSampleMask) {
                    for (uint32_t l = 0; l < N; ++l) {
                        const uint32_t id = prog.per_sample ? sid[l] : 0;
                        for (uint32_t c = 0; c < 4; ++c)
                            V(i, c, l) = io.sem == Sem::kSampleId ? id : io.sem == Sem::kSampleMask ? cover[l] & (prog.per_sample ? 1u << id : ~0u)
                                       : c == 0 ? U(float(spos[l][0] + 8) / 16) : c == 1 ? U(float(spos[l][1]) / 16 * fc_scale + 0.5f) : 0;
                    }
                    continue;
                }
                if (io.sem == Sem::kLayer || io.sem == Sem::kViewport) {
                    for (uint32_t c = 0; c < 4; ++c)
                        for (uint32_t l = 0; l < N; ++l) V(i, c, l) = io.sem == Sem::kLayer ? layer : view;
                    continue;
                }
                if (io.sem == Sem::kHelper) {
                    for (uint32_t c = 0; c < 4; ++c)
                        for (uint32_t l = 0; l < N; ++l) V(i, c, l) = o.lit >> l & 1 ? 0u : ~0u;
                    continue;
                }
                if (io.sem == Sem::kFrontFace) {
                    for (uint32_t c = 0; c < 4; ++c)
                        for (uint32_t l = 0; l < N; ++l) V(i, c, l) = front ? ~0u : 0u;
                    continue;
                }
                uint32_t n = 0;
                while (n < prog.fs_inputs.size() && (prog.fs_inputs[n].hole || prog.fs_inputs[n].sem != io.sem || prog.fs_inputs[n].index != io.index)) ++n;
                CHECK(n < prog.fs_inputs.size(), "%s: input %u has no attribute", name, i);
                if (n >= prog.fs_inputs.size()) return false;
                if (n >= eu::kSwizAttrs && io.sem != Sem::kPointCoord && io.sem != Sem::kPrimitiveId) { // in VUE order
                    const eu::VueSlot& v = (*o.cg.prev_vue)[prog.fs_first_slot + n - 2];
                    CHECK(v.sem == io.sem && v.index == io.index, "%s: attribute %u is not at its slot", name, n);
                }
                const eu::FsInput& fi = prog.fs_inputs[n];
                const uint32_t g = setup + 2 * n;
                ic.flat[i] = fi.flat;
                for (uint32_t c = 0; c < 4; ++c) {
                    const float a0 = F(V(i, c, 0)), cx = rng.f(-1, 1), cy = rng.f(-1, 1);
                    const uint32_t byte = (g + c / 2) * 32 + (c % 2) * 16;
                    sm.wr32(byte, U(cx)), sm.wr32(byte + 4, U(cy)), sm.wr32(byte + 12, U(a0));
                    ic.coef[(i * 4 + c) * 3] = cx, ic.coef[(i * 4 + c) * 3 + 1] = cy, ic.coef[(i * 4 + c) * 3 + 2] = a0;
                    for (uint32_t l = 0; l < N; ++l) {
                        const int* d = io.centroid && !prog.per_sample ? ic.cent[l] : spos[l]; // the latter 0 unless shaded per sample
                        float v[2];
                        sm.bary(io.interp == ir::Interp::kNoPerspective, l, d[0], d[1], v);
                        V(i, c, l) = fi.flat ? U(a0) : U(eusim::Machine::mad(eusim::Machine::mad(a0, v[1], cy), v[0], cx));
                    }
                }
            }
        }
        im.set_interp(fp ? ir_interp : nullptr, &ic);
        // interpreter, one quad at a time
        uint32_t done = 0;
        std::vector<uint32_t> want(m.outputs.size() * 4 * N);
        bool vote = false; // needs all channels in one run
        for (const ir::Inst& x : m.code) vote |= x.op == Op::kVoteAny;
        if (vote) {
            for (uint32_t i = 0; i < ni; ++i)
                for (uint32_t c = 0; c < 4; ++c)
                    for (uint32_t l = 0; l < N; ++l) im.in(i, 0, l / 4)->v[c][l % 4] = V(i, c, l);
            done = im.run(lanes, fp);
            for (size_t oi = 0; oi < m.outputs.size(); ++oi)
                for (uint32_t c = 0; c < 4; ++c)
                    for (uint32_t l = 0; l < N; ++l) want[(oi * 4 + c) * N + l] = im.out(uint32_t(oi), l / 4)->v[c][l % 4];
        }
        for (uint32_t qd = 0; qd < N / 4 && !vote; ++qd) {
            ic.quad = qd;
            for (uint32_t i = 0; i < ni; ++i)
                for (uint32_t c = 0; c < 4; ++c)
                    for (uint32_t l = 0; l < 4; ++l) im.in(i)->v[c][l] = V(i, c, qd * 4 + l);
            done |= im.run((lanes >> (qd * 4)) & 0xf, fp) << (qd * 4);
            for (size_t oi = 0; oi < m.outputs.size(); ++oi)
                for (uint32_t c = 0; c < 4; ++c)
                    for (uint32_t l = 0; l < 4; ++l) want[(oi * 4 + c) * N + qd * 4 + l] = im.out(uint32_t(oi))->v[c][l];
        }
        sm.run(insts);
        g_sbuf_reads += mem.reads;
        CHECK(stores || (!mem.writes && !mem.atomics), "%s: writes memory", name);
        g_store_msgs += mem.writes + mem.atomics;
        if (!hw.same()) {
            CHECK(false, "%s simd%u trial %u: memory differs", name, N, trial);
            ok = false;
        }
        if (!sm.error.empty()) {
            CHECK(false, "%s: simulator: %s", name, sm.error.c_str());
            ok = false;
            break;
        }
        uint32_t hw_done = lanes;
        if (fp && prog.kills) {
            hw_done = 0;
            for (uint32_t r = 0; r < 8; ++r)
                if (prog.color_mask >> r & 1) hw_done = sm.rt_lanes[r];
            if (!prog.color_mask) hw_done = done; // depth only / null RT: nothing observable
        }
        done &= o.lit, hw_done &= o.lit;
        CHECK(done == hw_done, "%s trial %u: completed lanes ir %x hw %x", name, trial, done, hw_done);
        for (size_t oi = 0; oi < m.outputs.size(); ++oi) {
            const ir::Io& io = m.outputs[oi];
            const unsigned ncomp = (io.sem == Sem::kDepth || io.sem == Sem::kPointSize || io.sem == Sem::kSampleMask || io.sem == Sem::kLayer || io.sem == Sem::kViewport) ? 1 : 4;
            bool written[4] = {};
            for (const auto& ins : m.code)
                for (uint32_t c = 0; c < 4; ++c) written[c] |= ins.dst.file == File::kOutput && ins.dst.index == oi && ((ins.dst.mask >> c) & 1);
            // VUE slot of a VS output
            uint32_t slot = ~0u, slot_c = 0;
            if (!fp) {
                if (io.sem == Sem::kPosition) slot = 1;
                else if (io.sem == Sem::kPointSize) slot = 0, slot_c = 3;
                else if (io.sem == Sem::kLayer || io.sem == Sem::kViewport) slot = 0, slot_c = io.sem == Sem::kLayer ? 1 : 2;
                else
                    for (size_t s = 0; s < prog.vue.size(); ++s)
                        if (prog.vue[s].sem == io.sem && prog.vue[s].index == io.index) slot = uint32_t(s + 2);
                CHECK(slot != ~0u, "%s: output %s %u has no VUE slot", name, sem_name(io.sem), io.index);
                if (slot == ~0u) continue;
            }
            for (unsigned c = 0; c < ncomp; ++c)
                for (unsigned l = 0; l < N; ++l) {
                    if (!((done >> l) & 1) || !written[c]) continue;
                    uint32_t w = want[(oi * 4 + c) * N + l];
                    if (io.sem == Sem::kSampleMask && o.cg.alpha_to_coverage && prog.color_mask & 1)
                        for (size_t k = 0; k < m.outputs.size(); ++k)
                            if (m.outputs[k].sem == Sem::kColor && !m.outputs[k].index) w &= alpha_samples(F(want[(k * 4 + 3) * N + l]));
                    uint32_t got;
                    if (fp) {
                        if (io.sem == Sem::kDepth) {
                            uint32_t r = 0;
                            while (prog.color_mask && !(prog.color_mask >> r & 1)) ++r;
                            got = sm.rt[r][l][4];
                        } else if (io.sem == Sem::kSampleMask) {
                            got = 0;
                            for (uint32_t r = 0; r < 8; ++r) {
                                if (r && !(prog.color_mask >> r & 1)) continue;
                                if (r && sm.rt[r][l][9] != got) CHECK(false, "%s: sample masks of targets differ", name);
                                got = sm.rt[r][l][9];
                            }
                            if ((w & 0xffff) == got) continue;
                        } else if (io.sem == Sem::kColor1) {
                            if (!prog.dual_source) continue; // dropped beside further targets
                            got = sm.rt[0][l][5 + c];
                        } else {
                            got = sm.rt[io.index][l][c];
                        }
                    } else {
                        got = sm.vue[l][slot][slot_c + c];
                    }
                    if (!close_bits(w, got, o.rel, o.exact)) {
                        CHECK(false, "%s trial %u: out %zu (%s %u).%c lane %u: ir %08x (%g) hw %08x (%g)", name, trial, oi,
                              sem_name(io.sem), io.index, "xyzw"[c], l, w, double(F(w)), got, double(F(got)));
                        ok = false;
                    }
                }
        }
        for (uint32_t l = 0; !fp && l < N; ++l)
            if (done >> l & 1) ok &= check_dists(name, m, prog, [&](uint32_t i, uint32_t c) { return want[(i * 4 + c) * N + l]; }, &sm.vue[l][0][0], o);
        if (fp && m.color0_all)
            for (uint32_t r = 1; r < o.cg.rt_count; ++r)
                for (uint32_t l = 0; l < N; ++l)
                    if (done >> l & 1)
                        for (uint32_t c = 0; c < 4; ++c)
                            if (sm.rt[r][l][c] != sm.rt[0][l][c]) {
                                CHECK(false, "%s: color0_all RT %u differs", name, r);
                                ok = false;
                                r = 8, l = N, c = 4;
                            }
    }
    if (!o.quiet && !g_max_grfs && g_optimize)
        std::printf("  %-28s simd%-2u insts %4u push %2u pull %u%s\n", name, N, prog.insts, prog.push_regs,
                    unsigned(prog.pull.size()), ok ? "" : "  MISMATCH");
    ir::interp::destroy(ip);
    if (out_prog) *out_prog = static_cast<eu::Program&&>(prog);
    return ok;
}

// Vertex programs run 8 lanes, fragment programs both widths; out_prog receives the SIMD8 program.
static bool diff_run(const char* name, const Module& m, Gen gen, unsigned trials, const RunOpts& o,
                     const std::vector<uint8_t>* cbufs = nullptr, eu::Program* out_prog = nullptr) {
    bool ok = diff_width(name, m, gen, trials, o, cbufs, out_prog, 8);
    if (m.stage != Stage::kFragment) return ok;
    uint32_t src1 = 0, rts = 0;
    for (const ir::Io& io : m.outputs) src1 += io.sem == Sem::kColor1, rts |= io.sem == Sem::kColor ? 1u << io.index : 0u;
    if (src1 && rts < 2) { // two source colours have no SIMD16 message
        eu::Program p;
        const char* err = nullptr;
        CHECK(eu::compile(m, o.cg, p, &err) && p.dual_source && !p.simd16, "%s: dual source program", name);
        return ok;
    }
    ok &= diff_width(name, m, gen, trials, o, cbufs, nullptr, 16);
    return ok;
}
