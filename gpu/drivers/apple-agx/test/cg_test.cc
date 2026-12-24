// Host test of the AGX shader compiler: compiled programs on the interpreter against the shared IR interpreter
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/apple-agx/compiler.h"
#include "core/shader/interp.h"
#include "agx_sim.h"
#include "scratch_rig.h"

#include <array>
#include <cfloat>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <random>
#include <string>
#include <vector>

namespace usr {
void* malloc(size_t n) { return std::malloc(n); }
void free(void* p) { std::free(p); }
} // namespace usr

using namespace fb::apple_agx;
namespace sh = gpu::shader;
namespace ip = gpu::shader::interp;
using agxsim::f;
using agxsim::u;
using sh::Op;

namespace {

constexpr uint32_t kLanes = 16;
constexpr float kPointSizeAlways = 2.5f;
int failures = 0, checks = 0, test_fails = 0;
std::string cur_test;
bool verbose = false;

#define EXPECT(c, ...)                                                                                                 \
    do {                                                                                                               \
        ++checks;                                                                                                      \
        if (!(c)) {                                                                                                    \
            ++failures;                                                                                                \
            if (++test_fails <= 3) {                                                                                   \
                std::printf("FAIL %s:%d [%s]: %s: ", __FILE__, __LINE__, cur_test.c_str(), #c);                       \
                std::printf(__VA_ARGS__);                                                                              \
                std::printf("\n");                                                                                     \
            }                                                                                                          \
        }                                                                                                              \
    } while (0)

void dump(const Program& p) {
    for (size_t i = 0; i < p.code.size(); i += 16) {
        std::printf("  %04zx:", i);
        for (size_t k = i; k < i + 16 && k < p.code.size(); ++k) std::printf(" %02x", p.code[k]);
        std::printf("\n");
    }
}

// Resources the uniforms, memory and texture model refer to
struct TexDims {
    uint32_t w = 16, h = 8, d = 4, layers = 3, levels = 4;
};
using Sbufs = std::map<uint8_t, std::vector<uint32_t>>;

struct Env {
    std::map<uint16_t, std::vector<uint32_t>> cbuf;
    TexDims tex[16];
    // Buffer textures: elements in tex[unit].w, the offset in elements past the 16-byte aligned address, the result
    // of an index outside
    struct TexBuf {
        uint32_t tail = 0;
        uint32_t outside[4] = {};
    };
    std::map<uint8_t, TexBuf> texbuf;
    bool vs = false;
    float fixed_point_size = 0.0f; // kPointSize b 0; b 1 reads kPointSizeAlways
    float lod_bias[16] = {};       // sampler LOD bias per unit, the key's lod_bias has to match
    Sbufs sbuf; // storage buffers by binding
    // Images: texels of comps words in x, y, layer order on the IR side; on the interpreter's side tiled as
    // layout.cc tiled_offset with tiles of 2^ltw x 2^lth texels, at img_addr
    struct Img {
        uint32_t w = 1, h = 1, d = 1, comps = 1;
        bool flt = false, slice = false;
        uint32_t slice_z = 0, ltw = 2, lth = 1;
        std::vector<uint32_t> texels;
        uint32_t per_row() const { return (w + (1u << ltw) - 1) >> ltw; }
        uint32_t row() const { return per_row() << (ltw + lth); }
        uint32_t layer() const { return row() * ((h + (1u << lth) - 1) >> lth); }
        uint64_t elem(uint32_t x, uint32_t y, uint32_t z) const {
            uint32_t in = 0;
            const uint32_t ix = x & ((1u << ltw) - 1), iy = y & ((1u << lth) - 1);
            for (uint32_t b = 0; b < 8; ++b) in |= (ix >> b & 1) << (2 * b) | (iy >> b & 1) << (2 * b + 1);
            return uint64_t{z} * layer() + uint64_t{y >> lth} * row() + uint64_t{x >> ltw} * (1u << (ltw + lth)) + in;
        }
    };
    std::map<uint8_t, Img> img;
    uint64_t img_addr(uint32_t u) const { return 0x600000000ull + u * 0x1000000ull; }
    uint64_t sbuf_addr(uint32_t b) const { return 0x540000000ull + b * 0x100000ull; }
    static constexpr uint64_t kNullAddr = 0x73ff00000ull, kGridAddr = 0x7a0000000ull;
    uint32_t groups[3] = {1, 1, 1}; // compute: workgroup counts of the dispatch
    // Fragment shaders with Key::cull_mask: coefficients of cull flag c (0-7) at each lane; all 0 culls the lane
    std::vector<std::array<uint32_t, 3>> cull_coef[8];
    uint32_t culled(uint8_t mask, uint32_t lanes) const {
        uint32_t r = 0;
        for (uint32_t c = 0; c < 8; ++c)
            for (uint32_t l = 0; (mask >> c & 1) && l < lanes && l < cull_coef[c].size(); ++l)
                if (!(cull_coef[c][l][0] << 1) && !(cull_coef[c][l][1] << 1) && !(cull_coef[c][l][2] << 1)) r |= 1u << l;
        return r;
    }
    uint64_t cbuf_addr(uint32_t b) const { return 0x10000000ull + b * 0x100000ull; }
    uint64_t attr_addr(uint32_t a) const { return 0x200000000ull + a * 0x1000000ull; }
};

uint32_t resolve(const Uniform& un, const Env& e) {
    switch (un.kind) {
    case UniformKind::kConstant: return un.value;
    case UniformKind::kCbufWord: {
        auto it = e.cbuf.find(static_cast<uint16_t>(un.a));
        return it != e.cbuf.end() && un.b / 4 < it->second.size() ? it->second[un.b / 4] : 0;
    }
    case UniformKind::kCbufAddrLo: return static_cast<uint32_t>(e.cbuf_addr(un.a));
    case UniformKind::kCbufAddrHi: return static_cast<uint32_t>(e.cbuf_addr(un.a) >> 32);
    case UniformKind::kAttribAddrLo: return static_cast<uint32_t>(e.attr_addr(un.a));
    case UniformKind::kAttribAddrHi: return static_cast<uint32_t>(e.attr_addr(un.a) >> 32);
    case UniformKind::kLodBias: return u(e.lod_bias[un.a]);
    case UniformKind::kTexSize: {
        const TexDims& d = e.tex[un.a];
        return un.b == 0 ? d.w : un.b == 1 ? d.h : un.b == 2 ? d.d : d.levels;
    }
    case UniformKind::kTexBuf: {
        auto it = e.texbuf.find(static_cast<uint8_t>(un.a));
        if (it == e.texbuf.end()) return 0;
        return un.b == 0 ? it->second.tail : un.b <= 4 ? it->second.outside[un.b - 1] : 0u;
    }
    case UniformKind::kBaseInstance: return 0;
    case UniformKind::kBlendColor: return 0;
    case UniformKind::kPointSize: return u(un.b ? kPointSizeAlways : e.fixed_point_size);
    case UniformKind::kSbufAddrLo: return static_cast<uint32_t>(e.sbuf.count(uint8_t(un.a)) ? e.sbuf_addr(un.a) : Env::kNullAddr);
    case UniformKind::kSbufAddrHi: return static_cast<uint32_t>((e.sbuf.count(uint8_t(un.a)) ? e.sbuf_addr(un.a) : Env::kNullAddr) >> 32);
    case UniformKind::kSbufLimit: {
        auto it = e.sbuf.find(static_cast<uint8_t>(un.a));
        const uint64_t n = it != e.sbuf.end() ? it->second.size() * 4 : 0;
        return n >= 4 ? static_cast<uint32_t>(n - 3) : 0;
    }
    case UniformKind::kImgSize:
    case UniformKind::kImgAddrLo:
    case UniformKind::kImgAddrHi:
    case UniformKind::kImgAtom: {
        auto it = e.img.find(static_cast<uint8_t>(un.a));
        if (it == e.img.end()) return un.kind == UniformKind::kImgAddrLo ? static_cast<uint32_t>(Env::kNullAddr)
                                    : un.kind == UniformKind::kImgAddrHi ? static_cast<uint32_t>(Env::kNullAddr >> 32) : 0u;
        const Env::Img& im = it->second;
        if (un.kind == UniformKind::kImgAddrLo) return static_cast<uint32_t>(e.img_addr(un.a));
        if (un.kind == UniformKind::kImgAddrHi) return static_cast<uint32_t>(e.img_addr(un.a) >> 32);
        if (un.kind == UniformKind::kImgSize) {
            const uint32_t v[5] = {im.w, im.h, im.slice ? 1 : im.d, im.slice_z, im.comps < 4 ? (im.flt ? u(1.0f) : 1u) : 0u};
            return un.b < 5 ? v[un.b] : 0u;
        }
        const uint32_t v[6] = {im.layer(), im.ltw, im.lth, im.row(), 1u << (im.ltw + im.lth),
                               im.comps == 1 ? (im.flt ? 2u : 1u) : 0u};
        return un.b < 6 ? v[un.b] : 0u;
    }
    case UniformKind::kGridAddrLo: return static_cast<uint32_t>(Env::kGridAddr);
    case UniformKind::kGridAddrHi: return static_cast<uint32_t>(Env::kGridAddr >> 32);
    case UniformKind::kStippleAddrLo: case UniformKind::kStippleAddrHi: return 0; // no stipple keys here
    case UniformKind::kSoAddrLo: case UniformKind::kSoAddrHi: case UniformKind::kSoStride: case UniformKind::kSoPrims:
    case UniformKind::kSoWritten: case UniformKind::kSoCount: case UniformKind::kSoFirst: case UniformKind::kSoBaseVertex:
    case UniformKind::kIndexAddrLo: case UniformKind::kIndexAddrHi: case UniformKind::kSoRunsAddrLo:
    case UniformKind::kSoRunsAddrHi: case UniformKind::kSoRuns: return 0; // stream output: encode_test
    case UniformKind::kNullAddrLo: return static_cast<uint32_t>(Env::kNullAddr);
    case UniformKind::kNullAddrHi: return static_cast<uint32_t>(Env::kNullAddr >> 32);
    }
    return 0xdeadbeef;
}

// Texture model of both sides: a function of what the lookup carries
struct TexIn {
    uint32_t unit = 0;
    bool txf = false, cube = false, shadow = false;
    int mode = 0; // 0 implicit, 1 bias, 2 lod
    float c[3] = {}, lodb = 0, ref = 0;
    int32_t ic[3] = {};
    uint32_t layer = 0, ilod = 0, sample = 0;
    float grad[6] = {}; // mode 3: d/dx, d/dy per coordinate
    uint32_t gather = 0, offset = 0; // gather: component + 1; offset: 4-bit fields
    bool lodq = false;
};
void texel(const TexIn& t, uint32_t out[4]) {
    if (t.txf) {
        const uint32_t x = static_cast<uint32_t>(t.ic[0]), y = static_cast<uint32_t>(t.ic[1]), z = static_cast<uint32_t>(t.ic[2]);
        out[0] = x + 16 * y + 256 * z + 4096 * t.ilod + t.unit * 65536;
        out[1] = t.layer;
        out[2] = x - y;
        out[3] = 7 + 16 * t.sample;
        return;
    }
    float gs = 0.0f;
    for (uint32_t k = 0; k < 6; ++k) gs += t.grad[k] * static_cast<float>(k + 1);
    out[0] = u(t.c[0] + 2.0f * t.c[1] + 4.0f * t.c[2] + 8.0f * static_cast<float>(t.layer) + 100.0f * static_cast<float>(t.unit) +
               0.125f * gs + 1000.0f * static_cast<float>(t.gather) + static_cast<float>(t.offset & 0xfff) / 64.0f);
    out[1] = u(t.c[0] * t.c[1] - t.c[2] + (t.lodq ? 50.0f : 0.0f));
    out[2] = u(t.lodb * static_cast<float>(t.mode));
    out[3] = u(static_cast<float>(t.mode) + (t.cube ? 10.0f : 0.0f) + (t.shadow ? (t.ref <= t.c[0] ? 100.0f : 200.0f) : 0.0f) +
               0.0f);
}
float f16(float x) { return agxsim::half_to_float(agxsim::float_to_half(x)); }
uint32_t layer_u16(float x) {
    if (std::isnan(x) || x <= 0.0f) return 0;
    const float r = std::nearbyint(x);
    return r >= 65535.0f ? 65535u : static_cast<uint32_t>(r);
}

struct Layout {
    int dims, layer, ref; // -1 none, -2 ref in s1.y
    bool cube;
};
Layout layout(sh::TexTarget t) {
    using T = sh::TexTarget;
    switch (t) {
    case T::k1D: case T::kBuffer: return {1, -1, -1, false};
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
    case T::k2DMSArray: return {2, 2, -1, false};
    default: return {2, -1, -1, false};
    }
}

// nir_lower_tex.c lower_gradient_cube_map in floats
float cube_lod(const ip::TexReq& q, uint32_t l, float size) {
    float p[3], dx[3], dy[3];
    for (int k = 0; k < 3; ++k) p[k] = f(q.src[0]->v[k][l]), dx[k] = f(q.src[1]->v[k][l]), dy[k] = f(q.src[2]->v[k][l]);
    const float ax = std::fabs(p[0]), ay = std::fabs(p[1]), az = std::fabs(p[2]);
    static const int kZ[3] = {0, 1, 2}, kY[3] = {0, 2, 1}, kX[3] = {1, 2, 0};
    const int* s = az >= std::fmax(ax, ay) ? kZ : ay >= std::fmax(ax, az) ? kY : kX;
    const float rz = 1.0f / p[s[2]];
    float m[2];
    for (int j = 0; j < 2; ++j) {
        const float* d = j ? dy : dx;
        float dot = 0.0f;
        for (int c = 0; c < 2; ++c) {
            const float v = rz * (d[s[c]] - p[s[c]] * (d[s[2]] * rz));
            dot += v * v;
        }
        m[j] = dot;
    }
    return -1.0f + 0.5f * std::log2(size * size * std::fmax(m[0], m[1]));
}

void ir_tex(void* user, const ip::TexReq& q) {
    const Env& e = *static_cast<const Env*>(user);
    const Layout L = layout(q.target);
    for (uint32_t l = 0; l < ip::kLanes; ++l) {
        uint32_t o[4] = {};
        if (q.op == Op::kTxs) {
            const TexDims& d = e.tex[q.unit];
            const uint32_t lod = q.src[0]->v[0][l];
            if (lod < d.levels) {
                auto mn = [&](uint32_t x) { return (x >> lod) ? x >> lod : 1u; };
                o[0] = mn(d.w), o[3] = d.levels;
                if (q.target == sh::TexTarget::k1DArray || q.target == sh::TexTarget::kShadow1DArray) o[1] = d.d;
                else if (L.dims >= 2 || L.cube) o[1] = mn(d.h);
                if (q.target == sh::TexTarget::k3D) o[2] = mn(d.d);
                else if (L.layer >= 0 && L.dims >= 2) o[2] = d.d;
            }
        } else if (q.target == sh::TexTarget::kBuffer) {
            // A linear 2D texture kTexBufWidth texels wide from the aligned address (agx_nir_lower_texture.c:118-122)
            const uint32_t i = q.src[0]->v[0][l];
            auto it = e.texbuf.find(static_cast<uint8_t>(q.unit));
            const Env::TexBuf tb = it != e.texbuf.end() ? it->second : Env::TexBuf{};
            if (i < e.tex[q.unit].w) {
                TexIn t;
                t.unit = q.unit, t.txf = true;
                t.ic[0] = static_cast<int32_t>((i + tb.tail) % kTexBufWidth), t.ic[1] = static_cast<int32_t>((i + tb.tail) / kTexBufWidth);
                texel(t, o);
            } else {
                for (int c = 0; c < 4; ++c) o[c] = tb.outside[c];
            }
        } else {
            TexIn t;
            const bool tg4 = q.op == Op::kTg4, txd = q.op == Op::kTxd;
            t.unit = q.unit, t.cube = L.cube, t.txf = q.op == Op::kTxf, t.shadow = L.ref != -1;
            t.mode = q.op == Op::kTxb ? 1 : q.op == Op::kTxl ? 2 : (e.vs && !t.txf && !tg4 && !txd) ? 2 : 0;
            t.lodq = q.op == Op::kLodq;
            if (tg4) t.gather = t.shadow ? 1 : (q.src[1]->v[0][l] & 3u) + 1;
            for (int k = 0; !t.txf && q.offset && k < L.dims; ++k) t.offset |= (static_cast<uint32_t>(q.offset[k]) & 0xfu) << 4 * k;
            const float qd = q.op == Op::kTxp ? f(q.src[0]->v[3][l]) : 1.0f;
            for (int k = 0; k < L.dims; ++k) {
                t.c[k] = f(q.src[0]->v[k][l]) / qd;
                t.ic[k] = static_cast<int32_t>(q.src[0]->v[k][l]) + (t.txf && q.offset ? q.offset[k] : 0);
            }
            if (L.layer >= 0) t.layer = t.txf ? q.src[0]->v[L.layer][l] & 0xffffu : layer_u16(f(q.src[0]->v[L.layer][l]));
            if (L.ref == -2) t.ref = f(q.src[1]->v[1][l]);
            else if (L.ref >= 0) t.ref = f(q.src[0]->v[L.ref][l]) / (L.ref == 3 ? 1.0f : qd);
            // GL 4.6 eq. 8.6: the sampler bias adds to implicit, biased and explicit LODs
            const float sb = t.txf || tg4 ? 0.0f : e.lod_bias[q.unit];
            if (q.op == Op::kTxb || q.op == Op::kTxl) t.lodb = f16(f(q.src[1]->v[0][l]) + sb);
            else if (txd && L.cube) t.mode = 2, t.lodb = f16(cube_lod(q, l, static_cast<float>(e.tex[q.unit].w)) + sb);
            else if (txd)
                for (int k = 0; k < L.dims; ++k)
                    for (int j = 0; j < 2; ++j) t.mode = 3, t.grad[2 * k + j] = f(q.src[1 + j]->v[k][l]) * std::exp2(sb);
            else if (sb != 0.0f) t.lodb = f16(sb), t.mode = t.mode ? t.mode : 1;
            if (t.txf && sh::is_ms(q.target)) t.sample = q.src[1]->v[0][l] & 0xffffu;
            else if (t.txf) t.ilod = q.src[1]->v[0][l] & 0xffffu;
            texel(t, o);
            if (t.lodq) o[2] = o[3] = 0;
        }
        for (int c = 0; c < 4; ++c) q.dst->v[c][l] = o[c];
    }
}

void sim_tex(const agxsim::TexCall& c, uint32_t out[4]) {
    TexIn t;
    t.unit = c.texture, t.txf = c.load;
    t.cube = c.dim == 6 || c.dim == 7;
    t.mode = c.lod_mode == 5 ? 1 : c.lod_mode == 6 ? 2 : c.lod_mode == 4 ? 3 : 0;
    for (uint32_t k = 0; k < c.ngrad && k < 6; ++k) t.grad[k] = c.grad[k];
    t.gather = c.gather ? (c.gather >> 1) + 1 : 0, t.lodq = c.query_lod;
    if (c.has_offset) t.offset = c.offset;
    for (uint32_t k = 0; k < c.comps && k < 3; ++k) t.c[k] = f(c.coord[k]), t.ic[k] = static_cast<int32_t>(c.coord[k]);
    if (c.array) t.layer = c.coord[c.comps] & 0xffffu;
    if (t.mode == 1 || t.mode == 2) t.lodb = c.lod;
    if (t.txf) t.ilod = c.lod_mode == 0 ? 0 : c.lod_raw, t.mode = 0;
    if (c.dim == 4 || c.dim == 8) t.sample = c.sample & 0xffffu;
    t.shadow = c.compare, t.ref = f(c.ref);
    texel(t, out);
}

bool denorm(float x) { return x != 0.0f && std::fabs(x) < FLT_MIN; }
bool close(uint32_t got, uint32_t want, bool is_float, float tol) {
    if (got == want) return true;
    if (!is_float) return false;
    float g = f(got), w = f(want);
    if (std::isnan(g) && std::isnan(w)) return true;
    if (denorm(g)) g = 0.0f;
    if (denorm(w)) w = 0.0f;
    if (g == w) return true;
    if (tol == 0.0f) return false;
    const float d = std::fabs(g - w), m = std::fabs(w) > 1.0f ? std::fabs(w) : 1.0f;
    return d <= tol * m;
}

// Lanes: four 2x2 quads side by side, lane x + 2 y within its quad
uint32_t lane_x(uint32_t l) { return (l >> 2) * 2 + (l & 1); }
uint32_t lane_y(uint32_t l) { return (l >> 1) & 1; }
float lane_val(uint32_t l, uint32_t k) {
    return 0.25f * static_cast<float>(l) - 1.5f + 0.375f * static_cast<float>(k) - 0.0625f * static_cast<float>((l * 7 + k * 3) % 5);
}

struct Opts {
    float tol = 2e-5f;
    bool is_float = true;
    bool expect_fail = false;
    uint32_t back = 0; // back facing lanes
    uint32_t helpers = 0; // fragment helper lanes: no memory writes, outputs not compared
    int mutations = 0; // mutation check: bit flips of executed instructions
    int scratch = -1;  // 1: registers must spill to the stack, 0: they must not
};

struct Outcome {
    bool ok = true;     // compiled
    bool ran = true;    // the interpreter ran without fault
    bool match = true;  // results agree
};

void print_module(const sh::Module& m);
// CG_ONLY=prefix: run only the tests whose name starts with it
bool skipped(const char* name) {
    const char* only = std::getenv("CG_ONLY");
    return only && std::strncmp(name, only, std::strlen(only));
}
uint64_t mut_steps = 1u << 17; // step limit of mutant runs: a multiple of the original's

// One run of a compiled fragment shader on the interpreter against the IR
// sw_compute.cc mem_access for storage buffers: aligned dwords inside, else loads 0 and stores dropped
uint32_t atom_model(sh::AtomOp op, uint32_t old, uint32_t x, uint32_t cmp) {
    using A = sh::AtomOp;
    switch (op) {
    case A::kAdd: return old + x;
    case A::kIMin: return static_cast<uint32_t>(std::min(static_cast<int32_t>(old), static_cast<int32_t>(x)));
    case A::kIMax: return static_cast<uint32_t>(std::max(static_cast<int32_t>(old), static_cast<int32_t>(x)));
    case A::kUMin: return std::min(old, x);
    case A::kUMax: return std::max(old, x);
    case A::kAnd: return old & x;
    case A::kOr: return old | x;
    case A::kXor: return old ^ x;
    case A::kXchg: return x;
    case A::kCmpXchg: return old == cmp ? x : old;
    }
    return old;
}

// Storage of the IR side: buffers, and the lanes that write (sw_compute.cc mem_access "writers")
struct IrMem {
    Sbufs bufs;
    std::map<uint8_t, Env::Img> img;
    uint32_t writers = ~0u;
    const ip::Machine* m = nullptr;
    std::vector<uint32_t>* shared = nullptr; // compute: shared memory words of the workgroup
};

void ir_mem(void* user, const ip::MemReq& q) {
    IrMem& im = *static_cast<IrMem*>(user);
    Sbufs& bufs = im.bufs;
    auto it = bufs.find(q.unit);
    const uint32_t writers = im.writers >> (ip::kLanes * im.m->group());
    if (q.op == sh::Op::kLdImg || q.op == sh::Op::kStImg || q.op == sh::Op::kAtomImg) {
        auto ii = im.img.find(q.unit);
        for (uint32_t l = 0; l < ip::kLanes; ++l) {
            if (!(q.lanes >> l & 1)) continue;
            const bool w = writers >> l & 1;
            uint32_t x = q.src[0]->v[0][l], y = 0, z = 0;
            switch (q.target) {
            case sh::TexTarget::k1D: break;
            case sh::TexTarget::k1DArray: z = q.src[0]->v[1][l]; break;
            case sh::TexTarget::k2D: y = q.src[0]->v[1][l]; break;
            default: y = q.src[0]->v[1][l], z = q.src[0]->v[2][l]; break;
            }
            Env::Img* t = ii != im.img.end() ? &ii->second : nullptr;
            const bool in = t && x < t->w && y < t->h && z < (t->slice ? 1 : t->d);
            uint32_t* px = in ? t->texels.data() + ((uint64_t{z} * t->h + y) * t->w + x) * t->comps : nullptr;
            if (q.op == sh::Op::kLdImg) {
                for (uint32_t c = 0; c < 4; ++c)
                    q.dst->v[c][l] = in && c < t->comps ? px[c] : c == 3 && t && t->comps < 4 ? (t->flt ? u(1.0f) : 1u) : 0u;
            } else if (q.op == sh::Op::kStImg) {
                for (uint32_t c = 0; in && w && c < t->comps; ++c) px[c] = q.src[1]->v[c][l];
            } else {
                const bool ok = in && t->comps == 1 && (!t->flt || q.atom == sh::AtomOp::kXchg);
                uint32_t old = ok ? px[0] : 0;
                if (ok && w) px[0] = atom_model(q.atom, old, q.src[1]->v[0][l], q.src[2]->v[0][l]);
                q.dst->v[0][l] = old;
            }
        }
        return;
    }
    const bool sh_op = q.op == sh::Op::kLdS || q.op == sh::Op::kStS || q.op == sh::Op::kAtomS;
    std::vector<uint32_t>* mem = sh_op ? im.shared : it != bufs.end() ? &it->second : nullptr;
    for (uint32_t l = 0; l < ip::kLanes; ++l) {
        if (!(q.lanes >> l & 1)) continue;
        const bool w = writers >> l & 1;
        if (q.op == sh::Op::kAtomG || q.op == sh::Op::kAtomS) {
            const uint32_t a = q.src[0]->v[0][l];
            const bool in = mem && !(a & 3) && uint64_t{a} + 4 <= mem->size() * 4;
            uint32_t old = 0;
            if (in) old = (*mem)[a / 4];
            if (in && w) (*mem)[a / 4] = atom_model(q.atom, old, q.src[1]->v[0][l], q.src[2]->v[0][l]);
            q.dst->v[0][l] = old;
            continue;
        }
        for (uint32_t c = 0; c < 4; ++c) {
            if (!(q.mask >> c & 1)) continue;
            const uint32_t a = q.src[0]->v[0][l] + 4 * c;
            const bool in = mem && !(a & 3) && uint64_t{a} + 4 <= mem->size() * 4;
            if (q.op == sh::Op::kStG || q.op == sh::Op::kStS) {
                if (in && w) (*mem)[a / 4] = q.src[1]->v[c][l];
            } else {
                q.dst->v[c][l] = in ? (*mem)[a / 4] : 0;
            }
        }
    }
}

// Interpreter side of images: tiled texels in memory, texture_load and image_write by the image's state registers
void sim_images(agxsim::Machine& s, const Env& env, const Program& p, const sh::Module& m) {
    for (auto& [u, im] : env.img) {
        std::vector<uint8_t> bytes(uint64_t{im.layer()} * (im.slice ? 1 : im.d) * im.comps * 4);
        for (uint32_t z = 0; z < (im.slice ? 1 : im.d); ++z)
            for (uint32_t y = 0; y < im.h; ++y)
                for (uint32_t x = 0; x < im.w; ++x)
                    std::memcpy(bytes.data() + im.elem(x, y, z) * im.comps * 4,
                                im.texels.data() + ((uint64_t{z} * im.h + y) * im.w + x) * im.comps, im.comps * 4);
        s.mem[env.img_addr(u)] = bytes;
    }
    auto decl = [&m](uint32_t u) -> const sh::Image* {
        for (const sh::Image& d : m.images)
            if (d.unit == u) return &d;
        return nullptr;
    };
    // Texel of an image access, nullptr when outside (the shader keeps those away from the hardware)
    auto texel = [&s, &env, decl](uint32_t u, uint32_t dim, const uint32_t* c, const char* what) -> uint8_t* {
        auto it = env.img.find(static_cast<uint8_t>(u));
        const sh::Image* d = decl(u);
        if (it == env.img.end() || !d) { s.fail(std::string(what) + " of an unbound image"); return nullptr; }
        const Env::Img& im = it->second;
        const bool arr = dim == 1 || dim == 3;
        const uint32_t want = d->target == sh::TexTarget::k1D ? 0 : d->target == sh::TexTarget::k1DArray ? 1
                            : d->target == sh::TexTarget::k3D || im.slice ? 5 : d->target == sh::TexTarget::k2D ? 2 : 3;
        if (dim != want) { s.fail(std::string(what) + " dim"); return nullptr; }
        const uint32_t x = c[0], y = dim == 0 || dim == 1 ? 0 : c[1];
        uint32_t z = dim == 1 ? c[1] & 0xffffu : dim == 3 ? c[2] & 0xffffu : dim == 5 ? c[2] : 0;
        if (im.slice) {
            if (z != im.slice_z) { s.fail(std::string(what) + " slice"); return nullptr; }
            z = 0;
        }
        (void)arr;
        if (x >= im.w || y >= im.h || z >= (im.slice ? 1 : im.d)) return nullptr;
        auto mi = s.mem.find(env.img_addr(u));
        return mi->second.data() + im.elem(x, y, z) * im.comps * 4;
    };
    const uint32_t tu = p.tex_units;
    agxsim::TexFn prev = s.tex;
    s.tex = [&s, &env, prev, texel, decl, tu](const agxsim::TexCall& c, uint32_t out[4]) {
        if (c.texture < tu) return prev(c, out);
        const uint32_t un = (c.texture - tu) / 2;
        const sh::Image* d = decl(un);
        if ((c.texture - tu) & 1 || !c.load || c.sampler || c.lod_mode != 6 || c.lod_raw || !d || c.coherent != d->writes) {
            s.fail("image load state");
            return;
        }
        if (s.pbe_dirty || s.atom_dirty) s.fail("image load before the image fence");
        uint32_t cw[3] = {c.coord[0], c.coord[1], c.coord[2]};
        if (c.array) cw[c.comps] = c.coord[c.comps];
        const uint8_t* px = texel(un, c.dim, cw, "image load");
        auto it = env.img.find(static_cast<uint8_t>(un));
        for (uint32_t k = 0; k < 4; ++k) out[k] = 0xdeadbeefu; // outside: the shader's select decides
        if (!px || it == env.img.end()) return;
        const Env::Img& im = it->second;
        for (uint32_t k = 0; k < 4; ++k) {
            uint32_t v = k == 3 ? (im.flt ? u(1.0f) : 1u) : 0u;
            if (k < im.comps) std::memcpy(&v, px + 4 * k, 4);
            out[k] = v;
        }
    };
    s.img_write = [&s, &env, texel, tu](const agxsim::ImgWrite& w) {
        if (w.pbe < tu || !((w.pbe - tu) & 1) || w.lod) { s.fail("image write state"); return; }
        const uint32_t u = (w.pbe - tu) / 2;
        uint8_t* px = texel(u, w.dim, w.coord, "image write");
        if (!px) { s.fail("image write outside"); return; }
        const Env::Img& im = env.img.at(static_cast<uint8_t>(u));
        std::memcpy(px, w.data, im.comps * 4);
    };
}

bool same_images(const agxsim::Machine& s, const Env& env, const std::map<uint8_t, Env::Img>& want, bool report) {
    bool ok = true;
    for (auto& [u, im] : want) {
        auto it = s.mem.find(env.img_addr(u));
        if (it == s.mem.end()) return false;
        for (uint32_t z = 0; z < (im.slice ? 1 : im.d); ++z)
            for (uint32_t y = 0; y < im.h; ++y)
                for (uint32_t x = 0; x < im.w; ++x)
                    for (uint32_t c = 0; c < im.comps; ++c) {
                        uint32_t g;
                        std::memcpy(&g, it->second.data() + (im.elem(x, y, z) * im.comps + c) * 4, 4);
                        const uint32_t wv = im.texels[((uint64_t{z} * im.h + y) * im.w + x) * im.comps + c];
                        if (g == wv) continue;
                        if (report && ok) EXPECT(false, "image %u (%u, %u, %u).%u: got %08x want %08x", u, x, y, z, c, g, wv);
                        ok = false;
                    }
    }
    return ok;
}

void sim_sbufs(agxsim::Machine& s, const Env& env) {
    for (auto& [b, words] : env.sbuf) {
        std::vector<uint8_t> bytes(words.size() * 4);
        std::memcpy(bytes.data(), words.data(), bytes.size());
        s.mem[env.sbuf_addr(b)] = bytes;
    }
    s.mem[Env::kNullAddr] = std::vector<uint8_t>(16);
}

bool same_sbufs(const agxsim::Machine& s, const Env& env, const Sbufs& want, bool report) {
    bool ok = true;
    for (auto& [b, words] : want) {
        auto it = s.mem.find(env.sbuf_addr(b));
        const bool same = it != s.mem.end() && it->second.size() == words.size() * 4 &&
                          !std::memcmp(it->second.data(), words.data(), it->second.size());
        ok &= same;
        for (size_t i = 0; !same && report && it != s.mem.end() && i < words.size(); ++i) {
            uint32_t g;
            std::memcpy(&g, it->second.data() + 4 * i, 4);
            if (g != words[i]) EXPECT(false, "storage buffer %u word %zu: got %08x want %08x", b, i, g, words[i]);
        }
    }
    return ok;
}

// Spilling programs take their stack from the helper program as on the hardware (scratch_rig.h)
void spill_stacks(agxsim::Machine& s, const Program& p) {
    static const uint32_t mask = 1;
    if (p.scratch_dwords) EXPECT(scratch_rig::attach(s, p.scratch_dwords, 0x7000000000ull, {1, 1, &mask}, 0, 8), "scratch layout");
}

// Each SIMD group that took a stack gave it back
void spill_check(const agxsim::Machine& s, Outcome& r, bool report) {
    if (!s.stack_hw || !r.ran) return;
    const bool ok = s.stack_hw->allocs && s.stack_hw->allocs == s.stack_hw->frees;
    if (report) EXPECT(ok, "stacks: %u taken, %u given back", s.stack_hw->allocs, s.stack_hw->frees);
    if (!ok) r.ran = false;
}

struct FsRun {
    const sh::Module& m;
    const Key& key;
    Env& env;
    const Opts& opt;
    const Program& p;
    FsRun(const sh::Module& mod, const Key& k, Env& e, const Opts& o, const Program& pr) : m(mod), key(k), env(e), opt(o), p(pr) {}

    std::vector<std::vector<uint32_t>> cf;
    uint32_t done = 0;
    uint32_t want_rt[kMaxRenderTargets][4][kLanes] = {}, want_z[kLanes] = {};
    IrMem irm; // storage buffers after the IR run
    bool have_rt[kMaxRenderTargets] = {}, have_z = false;

    void prepare(ip::Machine& mach) {
        uint32_t slots = kFsCfFirst;
        for (const Varying& v : p.varyings) slots = std::max(slots, v.slot + 4);
        cf.assign(slots, std::vector<uint32_t>(kLanes));
        for (uint32_t s = 0; s < slots; ++s)
            for (uint32_t l = 0; l < kLanes; ++l) cf[s][l] = u(lane_val(l, s) * 0.5f + 0.125f * static_cast<float>(s));
        for (uint32_t l = 0; l < kLanes; ++l) {
            cf[kFsCfW][l] = u(0.75f + 0.03125f * static_cast<float>(l));
            cf[kFsCfZ][l] = u(0.125f + 0.015625f * static_cast<float>(l));
        }
        auto set_in = [&](uint32_t i, uint32_t c, uint32_t l, uint32_t v) { mach.in(i, 0, l / 4)->v[c][l % 4] = v; };
        for (uint32_t i = 0; i < m.inputs.size(); ++i) {
            const sh::Io& io = m.inputs[i];
            for (uint32_t l = 0; l < kLanes; ++l) {
                if (io.sem == sh::Sem::kFragCoord) {
                    set_in(i, 0, l, u(static_cast<float>(lane_x(l)) + 0.5f));
                    set_in(i, 1, l, u(static_cast<float>(lane_y(l)) + 0.5f));
                    set_in(i, 2, l, cf[kFsCfZ][l]);
                    set_in(i, 3, l, cf[kFsCfW][l]);
                } else if (io.sem == sh::Sem::kFrontFace) {
                    set_in(i, 0, l, opt.back >> l & 1 ? 0u : ~0u);
                } else {
                    for (const Varying& v : p.varyings)
                        if (v.sem == io.sem && v.index == io.index)
                            for (uint32_t c = 0; c < 4; ++c) set_in(i, c, l, cf[v.slot + c][l]);
                }
            }
        }
    }

    // The IR side once
    bool reference() {
        ip::Program* prog = ip::create(m);
        if (!prog) return false;
        ip::Machine mach;
        mach.bind(prog);
        for (auto& [b, words] : env.cbuf) mach.set_cbuf(b, reinterpret_cast<const uint8_t*>(words.data()), words.size() * 4);
        mach.set_tex(ir_tex, &env);
        irm.bufs = env.sbuf, irm.img = env.img, irm.writers = ~opt.helpers, irm.m = &mach;
        mach.set_mem(ir_mem, &irm);
        prepare(mach);
        done = mach.run(0xffff, true) & ~env.culled(key.cull_mask, kLanes);
        for (uint32_t rt = 0; rt < kMaxRenderTargets; ++rt) {
            if (!key.rts[rt].used) continue;
            for (uint32_t o = 0; o < m.outputs.size(); ++o)
                if (m.outputs[o].sem == sh::Sem::kColor && m.outputs[o].index == (m.color0_all ? 0u : rt)) {
                    have_rt[rt] = true;
                    for (uint32_t c = 0; c < 4; ++c)
                        for (uint32_t l = 0; l < kLanes; ++l) want_rt[rt][c][l] = mach.out(o, l / 4)->v[c][l % 4];
                }
        }
        // alpha to coverage of one sample (sw_pipe.cc:666, rast.cc:784), then alpha to one
        for (uint32_t o = 0; key.alpha_to_coverage && o < m.outputs.size(); ++o)
            if (m.outputs[o].sem == sh::Sem::kColor && m.outputs[o].index == 0)
                for (uint32_t l = 0; l < kLanes; ++l)
                    if (!(f(mach.out(o, l / 4)->v[3][l % 4]) >= 0.5f)) done &= ~(1u << l);
        for (uint32_t rt = 0; key.alpha_to_one && rt < kMaxRenderTargets; ++rt)
            for (uint32_t l = 0; l < kLanes; ++l) want_rt[rt][3][l] = u(1.0f);
        // Early tests ignore the shader's depth (GL 4.6 15.2.4); memory writes force late tests of the interpolated Z
        bool stores = false, kills = key.alpha_to_coverage || (key.sample_mask & ((1u << key.samples) - 1u)) != (1u << key.samples) - 1u;
        for (const sh::Inst& in : m.code) {
            stores |= in.op == sh::Op::kStG || in.op == sh::Op::kAtomG || in.op == sh::Op::kStImg || in.op == sh::Op::kAtomImg;
            kills |= in.op == sh::Op::kKill;
        }
        for (uint32_t o = 0; o < m.outputs.size(); ++o) kills |= m.outputs[o].sem == sh::Sem::kDepth;
        early = m.early_depth && (stores || kills);
        for (uint32_t o = 0; o < m.outputs.size() && !early; ++o)
            if (m.outputs[o].sem == sh::Sem::kDepth) {
                have_z = true;
                for (uint32_t l = 0; l < kLanes; ++l) want_z[l] = mach.out(o, l / 4)->v[0][l % 4];
            }
        if (stores && !early && !have_z) {
            have_z = true;
            for (uint32_t l = 0; l < kLanes; ++l) want_z[l] = key.depth_never ? 0x7fc00000u : cf[kFsCfZ][l];
        }
        ip::destroy(prog);
        return true;
    }
    bool early = false;

    agxsim::Machine sim(const std::vector<uint8_t>& code, Outcome& r, bool report, size_t skip = SIZE_MAX, agxsim::Machine* init = nullptr) {
        agxsim::Machine s;
        s.lanes = kLanes, s.skip_pc = skip, s.record = report;
        s.garbage(static_cast<uint32_t>(p.code.size()));
        for (size_t k = 0; k < p.uniforms.size(); ++k) {
            const uint32_t v = resolve(p.uniforms[k], env);
            s.ureg[2 * k] = static_cast<uint16_t>(v), s.ureg[2 * k + 1] = static_cast<uint16_t>(v >> 16);
        }
        for (auto& [b, words] : env.cbuf) {
            std::vector<uint8_t> bytes(words.size() * 4);
            for (size_t i = 0; i < words.size(); ++i)
                for (int k = 0; k < 4; ++k) bytes[4 * i + k] = static_cast<uint8_t>(words[i] >> (8 * k));
            s.mem[env.cbuf_addr(b)] = bytes;
        }
        sim_sbufs(s, env);
        s.cf = cf;
        for (const Varying& v : p.varyings)
            if (v.sem == sh::Sem::kCullDist && v.index >= 2)
                for (uint32_t c = 0; c < 4; ++c) s.coef[v.slot + c] = env.cull_coef[4 * (v.index - 2) + c];
        for (uint32_t l = 0; l < kLanes; ++l)
            s.sr_pos[0][l] = lane_x(l), s.sr_pos[1][l] = lane_y(l), s.backfacing[l] = opt.back >> l & 1, s.helper[l] = opt.helpers >> l & 1;
        s.tex = sim_tex;
        sim_images(s, env, p, m);
        spill_stacks(s, p);
        if (init) *init = s;
        r.ran = s.run(code, report ? 1u << 22 : mut_steps);
        if (report) EXPECT(r.ran, "sim: %s after %llu instructions", s.err.c_str(), static_cast<unsigned long long>(s.steps));
        spill_check(s, r, report);
        if (!r.ran) {
            r.match = false;
            return s;
        }
        if (early && s.write_before_test) {
            r.match = false;
            if (report) EXPECT(false, "memory written before the early tests");
        }
        for (uint32_t l = 0; l < kLanes; ++l) {
            const bool alive = done >> l & 1;
            if (opt.helpers >> l & 1) continue;
            if ((alive || early) == s.killed[l]) {
                r.match = false;
                if (report) EXPECT(false, "lane %u discard: interp %d sim %d", l, alive, !s.killed[l]);
            }
            if (!alive) {
                if (!s.tile[l].empty()) {
                    r.match = false;
                    if (report) EXPECT(false, "discarded lane %u written", l);
                }
                continue;
            }
            for (uint32_t rt = 0; rt < kMaxRenderTargets; ++rt) {
                if (!have_rt[rt]) continue;
                for (uint32_t c = 0; c < 4; ++c) {
                    auto it = s.tile[l].find(key.rts[rt].offset + 4 * c);
                    const uint32_t got = it != s.tile[l].end() ? it->second : 0xfeedfaceu, want = want_rt[rt][c][l];
                    if (!close(got, want, opt.is_float, opt.tol)) {
                        r.match = false;
                        if (report)
                            EXPECT(false, "rt %u comp %u lane %u: got %08x (%g) want %08x (%g)", rt, c, l, got, f(got), want, f(want));
                    }
                }
            }
            if (have_z && !(s.depth_written[l] && close(s.depth[l], want_z[l], true, opt.tol))) {
                r.match = false;
                if (report) EXPECT(false, "depth lane %u: got %g want %g", l, f(s.depth[l]), f(want_z[l]));
            }
        }
        if (!same_sbufs(s, env, irm.bufs, report) || !same_images(s, env, irm.img, report)) r.match = false;
        return s;
    }
};

std::map<std::pair<uint32_t, uint32_t>, int> survivors; // opcode byte, bit: undetected flips
using RunFn = std::function<Outcome(const std::vector<uint8_t>&, size_t skip)>;

bool same_state(const agxsim::Machine& a, const agxsim::Machine& b) {
    for (uint32_t h = 0; h < 256; ++h)
        if (std::memcmp(a.r[h], b.r[h], sizeof(a.r[h][0]) * a.lanes)) return false;
    if (a.exec != b.exec || a.final_seen != b.final_seen || a.mem != b.mem || a.pending[0] != b.pending[0] || a.pending[1] != b.pending[1])
        return false;
    for (uint32_t l = 0; l < a.lanes; ++l)
        if (a.vary[l] != b.vary[l] || a.tile[l] != b.tile[l] || a.killed[l] != b.killed[l] || a.depth_written[l] != b.depth_written[l] ||
            a.depth[l] != b.depth[l] || a.killed_s[l] != b.killed_s[l] || a.tested_s[l] != b.tested_s[l] ||
            a.xtile[0][l] != b.xtile[0][l] || a.xtile[1][l] != b.xtile[1][l] || a.xtile[2][l] != b.xtile[2][l])
            return false;
    return true;
}

// Whether a flip changes what one instruction computes: original and mutant run alone on register files from a small
// value pool (equal operands are frequent) and random ones; flips that agree on all of them are equivalent mutants.
struct InstProbe {
    static constexpr int kStates = 8;
    std::vector<agxsim::Machine> st, want;
    std::vector<uint8_t> orig;
    bool ok[kStates] = {};
    InstProbe(const agxsim::Machine& init, const std::vector<uint8_t>& code, size_t pc, size_t size, std::mt19937& rng)
        : st(kStates, init), want(kStates), orig(code.data() + pc, code.data() + pc + size) {
        static const uint32_t pool[] = {0, 1, 2, 7, 0xffffffffu, 0x80000000u, 0x3f800000u, 0xbf000000u, 0x7fc00000u, 0x00010001u,
                                        0x3c003c00u, 0x40400000u};
        orig.push_back(0x88), orig.push_back(0);
        for (int k = 0; k < kStates; ++k) {
            for (uint32_t h = 0; h < 256; h += 2)
                for (uint32_t l = 0; l < init.lanes; ++l)
                    st[k].s32(h, l, k & 1 ? static_cast<uint32_t>(rng()) : pool[rng() % (sizeof(pool) / sizeof(pool[0]))]);
            for (uint32_t l = 0; l < init.lanes; ++l) st[k].r[0][l] = static_cast<uint16_t>(k < 2 ? 0 : rng() % 4);
            st[k].record = false;
            want[k] = st[k];
            ok[k] = want[k].run(orig, 1 << 10);
        }
    }
    bool equivalent(uint32_t bit) const {
        std::vector<uint8_t> mut = orig;
        mut[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
        for (int k = 0; k < kStates; ++k) {
            agxsim::Machine m = st[k];
            if (!ok[k] || !m.run(mut, 1 << 10) || !same_state(m, want[k])) return false;
        }
        return true;
    }
};

// Mutation check: a flipped bit has to change the results or fault. Equivalent mutants are left out: instructions a
// probe shows to have no effect when skipped, bits outside the decoded fields and flips that compute the same.
void mutate(const Program& p, const agxsim::Machine& init, const agxsim::Machine& s0, std::mt19937& rng, int n, const RunFn& run,
            int& tried, int& detected) {
    std::vector<size_t> insts;
    for (auto& [pc, size] : s0.insts) {
        const uint16_t op16 = static_cast<uint16_t>(p.code[pc] | p.code[pc + 1] << 8);
        if (op16 == 0x88 || op16 == 0x08) continue;
        insts.push_back(pc);
    }
    if (insts.empty()) return;
    mut_steps = 4 * s0.steps + 256;
    std::map<size_t, bool> live;
    std::map<size_t, std::unique_ptr<InstProbe>> probes;
    std::map<std::pair<size_t, uint32_t>, bool> equiv;
    const std::vector<uint8_t> code0(p.code.data(), p.code.data() + p.code.size());
    for (int k = 0, tries = 0; k < n && tries < 8 * n; ++tries) {
        const size_t pc = insts[rng() % insts.size()];
        auto lv = live.find(pc);
        if (lv == live.end()) {
            const Outcome o = run(code0, pc);
            lv = live.emplace(pc, !o.ran || !o.match).first;
        }
        if (!lv->second) continue;
        std::vector<uint32_t> bits;
        const auto& fu = s0.fields.at(pc);
        for (uint32_t b = 0; b < s0.insts.at(pc) * 8; ++b)
            if (fu[b / 8] >> (b % 8) & 1) bits.push_back(b);
        if (bits.empty()) continue;
        const uint32_t bit = bits[rng() % bits.size()];
        auto eq = equiv.find({pc, bit});
        if (eq == equiv.end()) {
            auto& pr = probes[pc];
            if (!pr) pr = std::make_unique<InstProbe>(init, code0, pc, s0.insts.at(pc), rng);
            eq = equiv.emplace(std::make_pair(pc, bit), pr->equivalent(bit)).first;
        }
        if (eq->second) continue;
        std::vector<uint8_t> code = code0;
        code[pc + bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
        const Outcome r = run(code, SIZE_MAX);
        ++tried, ++k;
        if (!r.ran || !r.match) ++detected;
        else if (verbose) ++survivors[{p.code[pc], bit}];
        if (r.ran && r.match && std::getenv("CG_SURVIVORS")) {
            std::printf("survivor %s pc %zu bit %u:", cur_test.c_str(), pc, bit);
            for (size_t i = 0; i < s0.insts.at(pc); ++i) std::printf(" %02x", p.code[pc + i]);
            std::printf("\n");
        }
    }
}

int mut_tried = 0, mut_detected = 0, rmut_tried = 0, rmut_detected = 0; // directed tests, random programs

void run_fs(const char* name, const sh::Module& m, const Key& key, Env& env, const Opts& opt = {}) {
    if (skipped(name)) return;
    cur_test = name, test_fails = 0;
    env.vs = false;
    const char* verr = nullptr;
    EXPECT(sh::validate(m, &verr), "invalid module: %s", verr ? verr : "?");
    Program p;
    const bool ok = compile(m, key, p);
    if (opt.expect_fail) {
        EXPECT(!ok, "compile was expected to fail");
        if (verbose && !ok) std::printf("  %s: fails as expected: %s\n", name, p.error);
        return;
    }
    EXPECT(ok, "compile failed: %s", p.error ? p.error : "?");
    if (!ok) return;
    EXPECT(opt.scratch < 0 || (p.scratch_dwords > 0) == (opt.scratch > 0), "scratch %u dwords", p.scratch_dwords);
    FsRun fr(m, key, env, opt, p);
    EXPECT(fr.reference(), "interp create");
    Outcome r;
    std::vector<uint8_t> code(p.code.data(), p.code.data() + p.code.size());
    agxsim::Machine init;
    const agxsim::Machine s = fr.sim(code, r, true, SIZE_MAX, &init);
    if (test_fails || verbose) dump(p);
    if (verbose)
        std::printf("  %s: %zu bytes, %zu uniforms, %u registers\n", name, p.code.size(), p.uniforms.size(), p.gprs);
    if (opt.mutations && r.ran && r.match) {
        std::mt19937 rng(static_cast<uint32_t>(std::hash<std::string>{}(name)));
        const bool rnd = !std::strncmp(name, "random", 6);
        const int t0 = mut_tried, d0 = mut_detected;
        mutate(p, init, s, rng, opt.mutations, [&](const std::vector<uint8_t>& c, size_t skip) {
            Outcome o;
            fr.sim(c, o, false, skip);
            return o;
        }, rnd ? rmut_tried : mut_tried, rnd ? rmut_detected : mut_detected);
        if (verbose && !rnd) std::printf("  %s: %d of %d mutations detected\n", name, mut_detected - d0, mut_tried - t0);
    }
}

// Compute: workgroups one after the other; the IR in groups of 16 invocations, the interpreter in SIMD groups of
// 32 threads, both running every group up to a barrier before any continues
struct CsRun {
    const sh::Module& m;
    Env& env;
    const Program& p;
    IrMem irm;
    CsRun(const sh::Module& mod, Env& e, const Program& pr) : m(mod), env(e), p(pr) {}
    uint32_t threads() const { return m.local_size[0] * m.local_size[1] * m.local_size[2]; }
    void ids(uint32_t i, uint32_t id[3]) const {
        const uint32_t* ls = m.local_size;
        id[0] = i % ls[0], id[1] = i / ls[0] % ls[1], id[2] = i / (ls[0] * ls[1]);
    }

    bool reference() {
        ip::Program* prog = ip::create(m);
        if (!prog) return false;
        const uint32_t n = threads(), runs = (n + ip::kRunLanes - 1) / ip::kRunLanes;
        std::vector<uint32_t> shared((m.shared_bytes + 3) / 4);
        ip::Machine mach;
        mach.bind(prog);
        for (auto& [b, words] : env.cbuf) mach.set_cbuf(b, reinterpret_cast<const uint8_t*>(words.data()), words.size() * 4);
        mach.set_tex(ir_tex, &env);
        irm.bufs = env.sbuf, irm.img = env.img, irm.writers = ~0u, irm.m = &mach, irm.shared = &shared;
        mach.set_mem(ir_mem, &irm);
        std::vector<ip::Machine::Context> ctx(runs);
        std::vector<bool> done(runs);
        for (auto& c : ctx)
            if (!mach.fork(c)) return false;
        uint32_t g3[3];
        for (g3[2] = 0; g3[2] < env.groups[2]; ++g3[2])
            for (g3[1] = 0; g3[1] < env.groups[1]; ++g3[1])
                for (g3[0] = 0; g3[0] < env.groups[0]; ++g3[0]) {
                    std::fill(shared.begin(), shared.end(), 0u);
                    for (uint32_t r = 0; r < runs; ++r) {
                        mach.swap(ctx[r]);
                        for (uint32_t l = 0; l < ip::kRunLanes; ++l) {
                            const uint32_t i = std::min(r * ip::kRunLanes + l, n - 1);
                            uint32_t id[3];
                            ids(i, id);
                            for (uint32_t k = 0; k < m.inputs.size(); ++k) {
                                ip::Reg& v = *mach.in(k, 0, l / ip::kLanes);
                                for (uint32_t c = 0; c < 4; ++c) {
                                    uint32_t x = 0;
                                    switch (m.inputs[k].sem) {
                                    case sh::Sem::kLocalId: x = c < 3 ? id[c] : 0; break;
                                    case sh::Sem::kGroupId: x = c < 3 ? g3[c] : 0; break;
                                    case sh::Sem::kNumGroups: x = c < 3 ? env.groups[c] : 0; break;
                                    case sh::Sem::kGlobalId: x = c < 3 ? g3[c] * m.local_size[c] + id[c] : 0; break;
                                    case sh::Sem::kLocalIndex: x = c ? 0 : i; break;
                                    default: break;
                                    }
                                    v.v[c][l % ip::kLanes] = x;
                                }
                            }
                        }
                        const uint32_t left = n - r * ip::kRunLanes;
                        mach.start(left >= ip::kRunLanes ? 0xffffu : (1u << left) - 1u, false, true);
                        done[r] = mach.resume();
                        mach.swap(ctx[r]);
                    }
                    for (bool left = true; left;) {
                        left = false;
                        for (uint32_t r = 0; r < runs; ++r) {
                            if (done[r]) continue;
                            mach.swap(ctx[r]);
                            done[r] = mach.resume();
                            mach.swap(ctx[r]);
                            left |= !done[r];
                        }
                    }
                }
        ip::destroy(prog);
        return true;
    }

    // One machine for the dispatch: SIMD groups swap their registers in, memory and threadgroup memory stay
    agxsim::Machine sim(const std::vector<uint8_t>& code, Outcome& r, bool report, size_t skip = SIZE_MAX, agxsim::Machine* init = nullptr) {
        agxsim::Machine s;
        s.lanes = agxsim::kMaxLanes, s.skip_pc = skip, s.record = report;
        s.garbage(static_cast<uint32_t>(p.code.size()));
        for (size_t k = 0; k < p.uniforms.size(); ++k) {
            const uint32_t v = resolve(p.uniforms[k], env);
            s.ureg[2 * k] = static_cast<uint16_t>(v), s.ureg[2 * k + 1] = static_cast<uint16_t>(v >> 16);
        }
        for (auto& [b, words] : env.cbuf) {
            std::vector<uint8_t> bytes(words.size() * 4);
            std::memcpy(bytes.data(), words.data(), bytes.size());
            s.mem[env.cbuf_addr(b)] = bytes;
        }
        std::vector<uint8_t> grid(12);
        std::memcpy(grid.data(), env.groups, 12);
        s.mem[Env::kGridAddr] = grid;
        sim_sbufs(s, env);
        s.tex = sim_tex;
        sim_images(s, env, p, m);
        spill_stacks(s, p);
        if (init) *init = s;
        std::vector<uint8_t> local(p.local_bytes);
        s.local = &local, s.yield_at_barrier = true;
        const uint32_t n = threads(), simds = (n + agxsim::kMaxLanes - 1) / agxsim::kMaxLanes;
        const uint64_t budget = report ? 1u << 24 : mut_steps;
        std::vector<agxsim::Machine::Group> gs(simds);
        uint32_t g3[3];
        r.ran = true;
        for (g3[2] = 0; g3[2] < env.groups[2] && r.ran; ++g3[2])
            for (g3[1] = 0; g3[1] < env.groups[1] && r.ran; ++g3[1])
                for (g3[0] = 0; g3[0] < env.groups[0] && r.ran; ++g3[0]) {
                    // threadgroup memory starts undefined
                    for (size_t i = 0; i < local.size(); ++i) local[i] = static_cast<uint8_t>(0xa5 ^ i);
                    std::vector<bool> done(simds);
                    for (uint32_t k = 0; k < simds; ++k) {
                        agxsim::Machine::Group& g = gs[k];
                        g.r.assign(&s.r[0][0], &s.r[0][0] + sizeof(s.r) / sizeof(s.r[0][0]));
                        g.lanes = std::min(agxsim::kMaxLanes, n - k * agxsim::kMaxLanes), g.resume_pc = 0, g.srv.clear();
                        for (uint32_t l = 0; l < g.lanes; ++l) {
                            const uint32_t i = k * agxsim::kMaxLanes + l;
                            uint32_t id[3];
                            ids(i, id);
                            for (uint32_t c = 0; c < 3; ++c) {
                                g.srv[0 + c][l] = g3[c], g.srv[48 + c][l] = id[c];
                                g.srv[80 + c][l] = g3[c] * m.local_size[c] + id[c];
                            }
                            g.srv[51][l] = i;
                        }
                    }
                    for (bool left = true; left && r.ran;) {
                        uint32_t waiting = 0, running = 0;
                        for (uint32_t k = 0; k < simds && r.ran; ++k) {
                            if (done[k]) continue;
                            ++running;
                            s.swap_group(gs[k]);
                            r.ran = s.run(code, budget);
                            const bool wait = s.at_barrier;
                            s.swap_group(gs[k]);
                            if (wait) ++waiting;
                            else done[k] = true;
                        }
                        if (r.ran && waiting && waiting != running) {
                            s.fail("threadgroup_barrier not reached by every SIMD group");
                            r.ran = false;
                        }
                        left = waiting != 0;
                    }
                }
        s.local = nullptr;
        if (report) EXPECT(r.ran, "sim: %s after %llu instructions", s.err.c_str(), static_cast<unsigned long long>(s.steps));
        spill_check(s, r, report);
        r.match = r.ran && same_sbufs(s, env, irm.bufs, report) && same_images(s, env, irm.img, report);
        return s;
    }
};

void run_cs(const char* name, const sh::Module& m, Env& env, int mutations, bool expect_fail = false) {
    if (skipped(name)) return;
    cur_test = name, test_fails = 0;
    const char* verr = nullptr;
    EXPECT(sh::validate(m, &verr), "invalid module: %s", verr ? verr : "?");
    Program p;
    Key k;
    for (auto& [u, im] : env.img)
        if (im.slice) k.img_slice |= 1u << u;
    const bool ok = compile(m, k, p);
    if (expect_fail) {
        EXPECT(!ok, "compile was expected to fail");
        return;
    }
    EXPECT(ok, "compile failed: %s", p.error ? p.error : "?");
    if (!ok) return;
    if (std::getenv("CG_PRINT")) print_module(m);
    CsRun cr(m, env, p);
    EXPECT(cr.reference(), "interp create");
    Outcome r;
    std::vector<uint8_t> code(p.code.data(), p.code.data() + p.code.size());
    agxsim::Machine init;
    const agxsim::Machine s = cr.sim(code, r, true, SIZE_MAX, &init);
    if (test_fails || verbose) dump(p);
    if (mutations && r.ran && r.match) {
        std::mt19937 rng(static_cast<uint32_t>(std::hash<std::string>{}(name)));
        const int t0 = mut_tried, d0 = mut_detected;
        mutate(p, init, s, rng, mutations, [&](const std::vector<uint8_t>& c, size_t skip) {
            Outcome o;
            cr.sim(c, o, false, skip);
            return o;
        }, mut_tried, mut_detected);
        if (verbose) std::printf("  %s: %d of %d mutations detected\n", name, mut_detected - d0, mut_tried - t0);
    }
}

// Vertex shaders: attributes in memory, varyings stored by st_var
struct VsAttrData {
    std::vector<uint8_t> bytes;
};

uint32_t attr_val(uint32_t loc, uint32_t e, uint32_t c) {
    return u(lane_val(e % 32, loc * 4 + c) * 2.0f + 0.5f * static_cast<float>(e / 32));
}

void run_vs(const char* name, const sh::Module& m, const Key& key, Env& env, const Opts& opt = {},
            std::function<uint32_t(uint32_t, uint32_t, uint32_t)> expect_attr = nullptr,
            std::function<std::vector<uint8_t>(uint32_t, uint32_t)> attr_bytes = nullptr, uint32_t iid_div = 0) {
    if (skipped(name)) return;
    cur_test = name, test_fails = 0;
    env.vs = true;
    const char* verr = nullptr;
    EXPECT(sh::validate(m, &verr), "invalid module: %s", verr ? verr : "?");
    Program p;
    const bool ok = compile(m, key, p);
    if (opt.expect_fail) {
        EXPECT(!ok, "compile was expected to fail");
        return;
    }
    EXPECT(ok, "compile failed: %s", p.error ? p.error : "?");
    if (!ok) return;
    EXPECT(opt.scratch < 0 || (p.scratch_dwords > 0) == (opt.scratch > 0), "scratch %u dwords", p.scratch_dwords);
    auto vid = [](uint32_t l) { return 3 * l + 1; };
    auto iid = [&](uint32_t l) { return iid_div ? l / iid_div : 2u; };
    // IR side
    ip::Program* prog = ip::create(m);
    ip::Machine mach;
    mach.bind(prog);
    for (auto& [b, words] : env.cbuf) mach.set_cbuf(b, reinterpret_cast<const uint8_t*>(words.data()), words.size() * 4);
    mach.set_tex(ir_tex, &env);
    IrMem irm;
    irm.bufs = env.sbuf, irm.img = env.img, irm.m = &mach;
    mach.set_mem(ir_mem, &irm);
    for (uint32_t i = 0; i < m.inputs.size(); ++i) {
        const sh::Io& io = m.inputs[i];
        for (uint32_t l = 0; l < kLanes; ++l)
            for (uint32_t c = 0; c < 4; ++c) {
                uint32_t v = 0;
                if (io.sem == sh::Sem::kVertexId) v = c == 0 ? vid(l) : 0;
                else if (io.sem == sh::Sem::kInstanceId) v = c == 0 ? iid(l) : 0;
                else {
                    const VertexAttrib& a = key.attribs[io.index];
                    const uint32_t e = a.divisor ? iid(l) / a.divisor : vid(l);
                    v = expect_attr ? expect_attr(io.index, e, c) : c < a.comps ? attr_val(io.index, e, c) : c == 3 ? u(1.0f) : 0u;
                }
                mach.in(i, 0, l / 4)->v[c][l % 4] = v;
            }
    }
    mach.run(0xffff, false);
    // simulator side
    auto sim = [&](const std::vector<uint8_t>& code, Outcome& r, bool report, size_t skip, agxsim::Machine* init) {
        agxsim::Machine s;
        s.lanes = kLanes, s.skip_pc = skip, s.record = report;
        s.garbage(static_cast<uint32_t>(p.code.size()));
        for (size_t k = 0; k < p.uniforms.size(); ++k) {
            const uint32_t v = resolve(p.uniforms[k], env);
            s.ureg[2 * k] = static_cast<uint16_t>(v), s.ureg[2 * k + 1] = static_cast<uint16_t>(v >> 16);
        }
        for (auto& [b, words] : env.cbuf) {
            std::vector<uint8_t> bytes(words.size() * 4);
            for (size_t i = 0; i < words.size(); ++i)
                for (int k = 0; k < 4; ++k) bytes[4 * i + k] = static_cast<uint8_t>(words[i] >> (8 * k));
            s.mem[env.cbuf_addr(b)] = bytes;
        }
        for (uint32_t a = 0; a < kMaxAttribs; ++a) {
            if (!key.attribs[a].used) continue;
            if (attr_bytes) {
                s.mem[env.attr_addr(a)] = attr_bytes(a, key.attribs[a].stride);
                continue;
            }
            const uint32_t stride = key.attribs[a].stride;
            std::vector<uint8_t> bytes(stride * 64 + 16);
            for (uint32_t e = 0; e < 64; ++e)
                for (uint32_t c = 0; c < key.attribs[a].comps; ++c)
                    for (int k = 0; k < 4; ++k) bytes[e * stride + 4 * c + k] = static_cast<uint8_t>(attr_val(a, e, c) >> (8 * k));
            s.mem[env.attr_addr(a)] = bytes;
        }
        for (uint32_t l = 0; l < kLanes; ++l) {
            s.s32(2 * kVsVertexIdReg, l, vid(l));
            s.s32(2 * kVsInstanceIdReg, l, iid(l));
        }
        sim_sbufs(s, env);
        s.tex = sim_tex;
        sim_images(s, env, p, m);
        spill_stacks(s, p);
        if (init) *init = s;
        r.ran = s.run(code, report ? 1u << 22 : mut_steps);
        if (report) {
            EXPECT(r.ran, "sim: %s", s.err.c_str());
            EXPECT(s.final_seen || !r.ran, "no final st_var");
        }
        spill_check(s, r, report);
        r.match = r.ran && s.final_seen && same_sbufs(s, env, irm.bufs, report) && same_images(s, env, irm.img, report);
        if (!r.ran) return s;
        auto out = [&](uint32_t o, uint32_t c, uint32_t l) { return mach.out(o, l / 4)->v[c][l % 4]; };
        for (uint32_t l = 0; l < kLanes; ++l) {
            for (uint32_t o = 0; o < m.outputs.size(); ++o) {
                const sh::Io& io = m.outputs[o];
                if (io.sem == sh::Sem::kClipDist) continue;
                uint32_t slot = ~0u, n = 4;
                if (io.sem == sh::Sem::kPosition) slot = 0;
                for (const Varying& v : p.varyings)
                    if (v.sem == io.sem && v.index == io.index) slot = v.slot, n = v.comps;
                if (slot == ~0u) continue;
                for (uint32_t c = 0; c < n; ++c) {
                    auto it = s.vary[l].find(slot + c);
                    uint32_t want = out(o, c, l);
                    if (key.clip_z_minus_one && io.sem == sh::Sem::kPosition && c == 2)
                        want = u((f(out(o, 2, l)) + f(out(o, 3, l))) * 0.5f);
                    if (key.points && io.sem == sh::Sem::kPointSize)
                        want = u(env.fixed_point_size > 0.0f ? env.fixed_point_size : std::fmax(f(want), 1.0f));
                    const uint32_t got = it != s.vary[l].end() ? it->second : 0xfeedfaceu;
                    const bool ok = close(got, want, opt.is_float, opt.tol);
                    if (!ok) r.match = false;
                    if (report)
                        EXPECT(ok, "output %u comp %u lane %u: got %08x (%g) want %08x (%g)", o, c, l, got, f(got), want, f(want));
                }
            }
            // cull flags: d >= 0 of the written distances as 1.0 / 0.0, 1.0 for the others
            for (const Varying& v : p.varyings) {
                if (v.sem != sh::Sem::kCullDist || v.index < 2) continue;
                for (uint32_t c = 0; c < 4; ++c) {
                    const uint32_t bit = 4 * (v.index - 2u) + c;
                    uint32_t want = u(1.0f);
                    for (uint32_t o = 0; o < m.outputs.size(); ++o)
                        if (m.outputs[o].sem == sh::Sem::kCullDist && m.outputs[o].index == bit / 4 && (key.cull_mask >> bit & 1))
                            want = f(out(o, c, l)) >= 0.0f ? u(1.0f) : 0u;
                    auto it = s.vary[l].find(v.slot + c);
                    const uint32_t got = it != s.vary[l].end() ? it->second : 0xfeedfaceu;
                    if (got != want) r.match = false;
                    if (report) EXPECT(got == want, "cull flag %u lane %u: got %08x want %08x", bit, l, got, want);
                }
            }
            // clip distances: planes up to the highest enabled one, disabled ones 0
            if (key.clip_planes) {
                const uint32_t n = 32u - static_cast<uint32_t>(__builtin_clz(key.clip_planes));
                uint32_t slot = ~0u, comps = 0;
                for (const Varying& v : p.varyings)
                    if (v.sem == sh::Sem::kClipDist) slot = v.slot, comps = v.comps;
                const bool laid = slot != ~0u && comps == n;
                if (!laid) r.match = false;
                if (report) EXPECT(laid, "clip distance slots");
                for (uint32_t i = 0; laid && i < n; ++i) {
                    uint32_t want = 0;
                    for (uint32_t o = 0; o < m.outputs.size(); ++o)
                        if (m.outputs[o].sem == sh::Sem::kClipDist && m.outputs[o].index == i / 4 && (key.clip_planes >> i & 1))
                            want = out(o, i % 4, l);
                    auto it = s.vary[l].find(slot + i);
                    const uint32_t got = it != s.vary[l].end() ? it->second : 0xfeedfaceu;
                    if (got != want) r.match = false;
                    if (report) EXPECT(got == want, "clip distance %u lane %u: got %08x want %08x", i, l, got, want);
                }
            }
            // points without a point size output: the fixed size
            bool has_psize = false;
            for (const sh::Io& io : m.outputs) has_psize |= io.sem == sh::Sem::kPointSize;
            if (key.points && !has_psize) {
                uint32_t slot = ~0u;
                for (const Varying& v : p.varyings)
                    if (v.sem == sh::Sem::kPointSize) slot = v.slot;
                auto it = slot != ~0u ? s.vary[l].find(slot) : s.vary[l].end();
                const bool ok = it != s.vary[l].end() && it->second == u(kPointSizeAlways);
                if (!ok) r.match = false;
                if (report) EXPECT(ok, "fixed point size lane %u", l);
            }
            // stores past the outputs count as wrong results
            for (auto& [idx, v] : s.vary[l]) {
                (void)v;
                bool known = idx < 4;
                for (const Varying& vr : p.varyings) known |= idx >= vr.slot && idx < vr.slot + vr.comps;
                if (!known) r.match = false;
            }
        }
        return s;
    };
    Outcome r;
    const std::vector<uint8_t> code(p.code.data(), p.code.data() + p.code.size());
    agxsim::Machine init;
    const agxsim::Machine s = sim(code, r, true, SIZE_MAX, &init);
    if (opt.mutations && r.ran && r.match) {
        std::mt19937 rng(static_cast<uint32_t>(std::hash<std::string>{}(name)));
        const bool rnd = !std::strncmp(name, "random", 6);
        const int t0 = mut_tried, d0 = mut_detected;
        mutate(p, init, s, rng, opt.mutations, [&](const std::vector<uint8_t>& c, size_t skip) {
            Outcome o;
            sim(c, o, false, skip, nullptr);
            return o;
        }, rnd ? rmut_tried : mut_tried, rnd ? rmut_detected : mut_detected);
        if (verbose && !rnd) std::printf("  %s: %d of %d mutations detected\n", name, mut_detected - d0, mut_tried - t0);
    }
    if (test_fails || verbose) dump(p);
    ip::destroy(prog);
}

// IR builder shorthands
sh::Src R(uint32_t r, uint8_t s = sh::kSwzId) { return sh::rsrc(r, s); }
sh::Src I(uint32_t i, uint8_t s = sh::kSwzId) { return sh::isrc(i, s); }
sh::Src X(uint32_t r) { return sh::rsrc(r, sh::swz_rep(0)); }
sh::Dst D(uint32_t r, uint8_t m = sh::kMaskAll) { return sh::rdst(r, m); }
sh::Dst O(uint32_t o, uint8_t m = sh::kMaskAll) { return sh::odst(o, m); }

Key key_rts(uint32_t n = 1) {
    Key k;
    for (uint32_t i = 0; i < n; ++i) k.rts[i].used = true, k.rts[i].fmt = isa::MemFmt::kI32, k.rts[i].offset = 16 * i;
    return k;
}

sh::Module fs_module() {
    sh::Module m;
    m.stage = sh::Stage::kFragment;
    return m;
}

// ---- fragment shader tests

void t_fs_const() {
    sh::Module m = fs_module();
    const uint32_t o = m.output(sh::Sem::kColor, 0);
    m.emit(Op::kMov, O(o), sh::msrc(m.imm_f(0.25f, 0.5f, 1.0f, -2.0f)));
    Env e;
    run_fs("fs const", m, key_rts(), e);
}

void t_fs_varyings() {
    sh::Module m = fs_module();
    const uint32_t a = m.input(sh::Sem::kGeneric, 0, sh::Interp::kSmooth);
    const uint32_t b = m.input(sh::Sem::kGeneric, 1, sh::Interp::kFlat, 0x3);
    const uint32_t c = m.input(sh::Sem::kTexCoord, 0, sh::Interp::kNoPerspective, 0x5);
    const uint32_t o = m.output(sh::Sem::kColor, 0);
    const uint32_t t = m.temp();
    m.emit(Op::kAdd, D(t), I(a), I(b, sh::swz(0, 1, 1, 0)));
    m.emit(Op::kMad, D(t, 0x3), R(t), I(c, sh::swz(0, 2, 0, 2)), I(a, sh::swz(3, 2, 1, 0)));
    m.emit(Op::kMov, O(o), R(t));
    Env e;
    run_fs("fs varyings", m, key_rts(), e);
    // link order from the vertex shader
    Key k = key_rts();
    sh::Io l0, l1, l2;
    l0.sem = sh::Sem::kTexCoord, l1.sem = sh::Sem::kGeneric, l1.index = 1, l2.sem = sh::Sem::kGeneric;
    k.link.push(l0), k.link.push(l1), k.link.push(l2);
    run_fs("fs varyings linked", m, k, e);
}

void t_fs_float_ops() {
    struct Case {
        const char* name;
        Op op;
        int srcs;
        float tol;
    };
    const Case cs[] = {
        {"mul", Op::kMul, 2, 0}, {"min", Op::kMin, 2, 0}, {"max", Op::kMax, 2, 0}, {"dp3", Op::kDp3, 2, 1e-5f},
        {"dp4", Op::kDp4, 2, 1e-5f}, {"dp2", Op::kDp2, 2, 1e-5f}, {"rcp", Op::kRcp, 1, 1e-6f}, {"rsq", Op::kRsq, 1, 1e-6f},
        {"sqrt", Op::kSqrt, 1, 1e-6f}, {"exp2", Op::kExp2, 1, 1e-6f}, {"log2", Op::kLog2, 1, 1e-6f},
        {"pow", Op::kPow, 2, 1e-5f}, {"sin", Op::kSin, 1, 2e-6f}, {"cos", Op::kCos, 1, 2e-6f},
        {"floor", Op::kFloor, 1, 0}, {"ceil", Op::kCeil, 1, 0}, {"fract", Op::kFract, 1, 0},
        {"trunc", Op::kTrunc, 1, 0}, {"round", Op::kRound, 1, 0}, {"sign", Op::kSign, 1, 0},
        {"div", Op::kDiv, 2, 1e-6f}, {"slt", Op::kSlt, 2, 0}, {"sge", Op::kSge, 2, 0}, {"seq", Op::kSeq, 2, 0},
        {"sne", Op::kSne, 2, 0}, {"sle", Op::kSle, 2, 0}, {"sgt", Op::kSgt, 2, 0}, {"add", Op::kAdd, 2, 0},
        {"mad", Op::kMad, 3, 1e-6f},
    };
    for (const Case& c : cs) {
        sh::Module m = fs_module();
        const uint32_t a = m.input(sh::Sem::kGeneric, 0);
        const uint32_t b = m.input(sh::Sem::kGeneric, 1, sh::Interp::kFlat);
        const uint32_t o = m.output(sh::Sem::kColor, 0);
        const uint32_t t = m.temp(2);
        const bool pos = c.op == Op::kLog2 || c.op == Op::kRsq || c.op == Op::kSqrt || c.op == Op::kPow;
        if (pos) m.emit(Op::kMov, D(t), sh::abs(I(a)));
        else m.emit(Op::kMul, D(t), I(a), sh::msrc(m.imm_f(3.0f, -2.5f, 7.0f, 0.5f)));
        m.emit(Op::kMov, D(t + 1), I(b));
        // equal operands in some lanes for the comparisons
        if (c.srcs > 1 && c.op != Op::kPow) m.emit(Op::kMov, D(t + 1, 0x1), R(t, sh::swz_rep(1)));
        if (c.op == Op::kPow) m.emit(Op::kMul, D(t + 1), R(t + 1), sh::msrc(m.imm_f(0.5f, 0.5f, 0.5f, 0.5f)));
        m.emit(c.op, O(o), R(t), c.srcs > 1 ? R(t + 1, sh::swz(1, 0, 3, 2)) : sh::Src{}, c.srcs > 2 ? R(t + 1) : sh::Src{});
        Env e;
        Opts op;
        op.tol = c.tol;
        run_fs((std::string("fs ") + c.name).c_str(), m, key_rts(), e, op);
    }
    // source modifiers, saturate, immediates
    sh::Module m = fs_module();
    const uint32_t a = m.input(sh::Sem::kGeneric, 0);
    const uint32_t o = m.output(sh::Sem::kColor, 0);
    const uint32_t t = m.temp(), q = m.temp();
    m.emit(Op::kAdd, D(t), sh::neg(I(a)), sh::abs(I(a, sh::swz(1, 2, 3, 0))));
    m.emit(Op::kMul, D(t, 0x3), sh::neg(R(t)), sh::neg(sh::abs(I(a))));
    m.emit(Op::kMov, D(q), sh::neg(sh::abs(R(t))));
    m.emit(Op::kMin, D(q, 0x5), sh::neg(R(q)), sh::abs(R(t)));
    m.emit(Op::kMax, D(q, 0x2), sh::msrc(m.imm_f(0.1f, -0.75f, 2.0f, 0.0f)), R(t));
    m.emit(Op::kSel, D(q, 0x8), sh::msrc(m.imm_u(1, 0, 1, 0), sh::swz_rep(1)), R(t), sh::neg(R(q)));
    sh::Inst& s = m.emit(Op::kAdd, D(t), R(t), sh::neg(I(a, sh::swz(3, 3, 1, 1))));
    s.dst.sat = true;
    sh::Inst& s2 = m.emit(Op::kMov, D(q, 0x3), sh::neg(R(q)));
    s2.dst.sat = true;
    m.emit(Op::kAdd, O(o), R(t), R(q));
    Env e;
    run_fs("fs modifiers sat", m, key_rts(), e);
}

void t_fs_int_ops() {
    sh::Module m = fs_module();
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
    m.emit(Op::kShl, D(j, 0x8), R(j), R(i, sh::swz_rep(0)));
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
    Env e;
    Opts op;
    op.is_float = false;
    op.mutations = 60;
    run_fs("fs int ops", m, key_rts(3), e, op);
}

// Integer division edges: operand pairs from a constant buffer indexed by the pixel
void t_fs_idiv() {
    sh::Module m = fs_module();
    const uint32_t fc = m.input(sh::Sem::kFragCoord, 0);
    const uint32_t o0 = m.output(sh::Sem::kColor, 0), o1 = m.output(sh::Sem::kColor, 1);
    m.cbuf(0, 16);
    const uint32_t t = m.temp(), idx = m.temp(), v = m.temp();
    m.emit(Op::kF2I, D(t, 0x3), I(fc));
    m.emit(Op::kShl, D(idx, 0x1), R(t, sh::swz_rep(1)), sh::msrc(m.imm_u(3, 3, 3, 3)));
    m.emit(Op::kIAdd, D(idx, 0x1), R(idx), R(t));
    sh::Src cs = sh::csrc(0, 0);
    cs.rel = idx, cs.rel_comp = 0;
    m.emit(Op::kMov, D(v), cs);
    m.emit(Op::kIDiv, O(o0, 0x1), R(v, sh::swz_rep(0)), R(v, sh::swz_rep(1)));
    m.emit(Op::kIMod, O(o0, 0x2), R(v, sh::swz_rep(0)), R(v, sh::swz_rep(1)));
    m.emit(Op::kUDiv, O(o0, 0x4), R(v, sh::swz_rep(0)), R(v, sh::swz_rep(1)));
    m.emit(Op::kUMod, O(o0, 0x8), R(v, sh::swz_rep(0)), R(v, sh::swz_rep(1)));
    m.emit(Op::kUDiv, O(o1, 0x1), R(v, sh::swz_rep(2)), R(v, sh::swz_rep(3)));
    m.emit(Op::kIDiv, O(o1, 0x2), R(v, sh::swz_rep(2)), R(v, sh::swz_rep(3)));
    m.emit(Op::kUMod, O(o1, 0x4), R(v, sh::swz_rep(2)), R(v, sh::swz_rep(3)));
    m.emit(Op::kIMod, O(o1, 0x8), R(v, sh::swz_rep(2)), R(v, sh::swz_rep(3)));
    std::mt19937 rng(7);
    const uint32_t edge[][2] = {{0x80000000u, 0xffffffffu}, {7, 0}, {0xffffffffu, 1}, {0xffffffffu, 0xffffffffu},
                                {0x80000000u, 1}, {12345, 7}, {0xfffffff9u, 2}, {100, 0xfffffffdu},
                                {0xfffffffeu, 0xfffffffdu}, {0, 5}, {0x7fffffffu, 0x80000000u}, {0x80000000u, 0x80000000u},
                                {1u << 31 | 12345, 3}, {0xfffffffeu, 0x7fffffffu}, {3, 0xfffffffeu}, {999999937u, 65521u}};
    Env e;
    auto& cb = e.cbuf[0];
    cb.resize(64);
    for (uint32_t l = 0; l < 16; ++l) {
        cb[4 * l] = edge[l][0], cb[4 * l + 1] = edge[l][1];
        cb[4 * l + 2] = rng(), cb[4 * l + 3] = rng() >> (rng() % 32);
    }
    Opts op;
    op.is_float = false;
    op.mutations = 60;
    run_fs("fs idiv", m, key_rts(2), e, op);
}

void t_fs_cf() {
    sh::Module m = fs_module();
    const uint32_t a = m.input(sh::Sem::kGeneric, 0);
    const uint32_t o = m.output(sh::Sem::kColor, 0);
    const uint32_t t = m.temp(), c = m.temp();
    m.emit(Op::kMov, D(t), sh::msrc(m.imm_f(1, 2, 3, 4)));
    m.emit(Op::kSlt, D(c), I(a), sh::msrc(m.imm_f(0, 0, 0.5f, 0)));
    m.emit(Op::kIf, {}, X(c));
    m.emit(Op::kAdd, D(t, 0x1), R(t), I(a));
    m.emit(Op::kIf, {}, sh::rsrc(c, sh::swz_rep(2)));
    m.emit(Op::kMul, D(t, 0x2), R(t), I(a));
    m.emit(Op::kElse);
    m.emit(Op::kMov, D(t, 0x4), I(a, sh::swz_rep(3)));
    m.emit(Op::kEndIf);
    m.emit(Op::kElse);
    m.emit(Op::kMov, D(t, 0x8), sh::neg(I(a)));
    m.emit(Op::kIf, {}, sh::rsrc(c, sh::swz_rep(1)));
    m.emit(Op::kRet);
    m.emit(Op::kEndIf);
    m.emit(Op::kMov, D(t, 0x1), sh::msrc(m.imm_f(9, 9, 9, 9)));
    m.emit(Op::kEndIf);
    m.emit(Op::kMov, O(o), R(t));
    Env e;
    Opts op;
    op.mutations = 40;
    run_fs("fs cf", m, key_rts(), e, op);
}

void t_fs_loop() {
    // per-lane trip counts, break and continue in nested ifs, a nested loop
    sh::Module m = fs_module();
    const uint32_t fc = m.input(sh::Sem::kFragCoord, 0);
    const uint32_t o = m.output(sh::Sem::kColor, 0);
    const uint32_t n = m.temp(), i = m.temp(), acc = m.temp(), c = m.temp(), j = m.temp();
    const uint32_t one = m.imm_u(1, 1, 1, 1), three = m.imm_u(3, 3, 3, 3);
    m.emit(Op::kF2I, D(n), I(fc));
    m.emit(Op::kIAdd, D(n, 0x1), R(n), R(n, sh::swz_rep(1)));
    m.emit(Op::kMov, D(i), sh::msrc(m.imm_u(0, 0, 0, 0)));
    m.emit(Op::kMov, D(acc), sh::msrc(m.imm_u(0, 0, 0, 0)));
    m.emit(Op::kLoop);
    m.emit(Op::kIAdd, D(i, 0x1), R(i), sh::msrc(one));
    m.emit(Op::kIGe, D(c, 0x1), R(i), R(n));
    m.emit(Op::kIf, {}, X(c));
    m.emit(Op::kBreak);
    m.emit(Op::kEndIf);
    m.emit(Op::kAnd, D(c, 0x2), R(i, sh::swz_rep(0)), sh::msrc(one));
    m.emit(Op::kIf, {}, sh::rsrc(c, sh::swz_rep(1)));
    m.emit(Op::kIEq, D(c, 0x4), R(i, sh::swz_rep(0)), sh::msrc(three));
    m.emit(Op::kIf, {}, sh::rsrc(c, sh::swz_rep(2)));
    m.emit(Op::kCont);
    m.emit(Op::kEndIf);
    m.emit(Op::kIAdd, D(acc, 0x1), R(acc), R(i));
    m.emit(Op::kEndIf);
    m.emit(Op::kMov, D(j, 0x1), sh::msrc(m.imm_u(0, 0, 0, 0)));
    m.emit(Op::kLoop);
    m.emit(Op::kIGe, D(c, 0x8), R(j, sh::swz_rep(0)), R(i));
    m.emit(Op::kIf, {}, sh::rsrc(c, sh::swz_rep(3)));
    m.emit(Op::kBreak);
    m.emit(Op::kEndIf);
    m.emit(Op::kIAdd, D(acc, 0x2), R(acc), sh::msrc(three));
    m.emit(Op::kIAdd, D(j, 0x1), R(j), sh::msrc(one));
    m.emit(Op::kEndLoop);
    m.emit(Op::kEndLoop);
    m.emit(Op::kMov, O(o), R(acc));
    Env e;
    Opts op;
    op.is_float = false;
    op.mutations = 40;
    run_fs("fs loop", m, key_rts(), e, op);
}

void t_fs_discard() {
    sh::Module m = fs_module();
    const uint32_t a = m.input(sh::Sem::kGeneric, 0);
    const uint32_t o = m.output(sh::Sem::kColor, 0);
    const uint32_t c = m.temp();
    m.emit(Op::kSlt, D(c), I(a), sh::msrc(m.imm_f(0, 0, 0, 0)));
    m.emit(Op::kKill, {}, X(c));
    m.emit(Op::kIf, {}, sh::rsrc(c, sh::swz_rep(3)));
    m.emit(Op::kKill);
    m.emit(Op::kEndIf);
    m.emit(Op::kMov, O(o), I(a));
    Env e;
    Opts op;
    op.mutations = 20;
    run_fs("fs discard", m, key_rts(), e, op);
}

void t_fs_uniforms() {
    // direct constant buffer words, many of them: uniform registers, then loads, then constants as moves
    for (uint32_t n : {8u, 80u, 300u}) {
        sh::Module m = fs_module();
        const uint32_t a = m.input(sh::Sem::kGeneric, 0);
        const uint32_t o = m.output(sh::Sem::kColor, 0);
        m.cbuf(0, n);
        m.cbuf(3, 4);
        const uint32_t t = m.temp();
        m.emit(Op::kMov, D(t), I(a));
        for (uint32_t i = 0; i < n; ++i) {
            m.emit(Op::kMad, D(t), R(t), sh::csrc(0, i, sh::swz(i & 3, (i + 1) & 3, (i + 2) & 3, (i + 3) & 3)), sh::csrc(3, i & 3));
            if (n == 300) m.emit(Op::kAdd, D(t), R(t), sh::msrc(m.imm_f(0.001f * float(i), 0.0013f * float(i), 0.0017f * float(i), 0.0019f * float(i))));
        }
        m.emit(Op::kMov, O(o), R(t));
        Env e;
        auto& cb = e.cbuf[0];
        for (uint32_t i = 0; i < 4 * n; ++i) cb.push_back(u(0.5f + 0.001f * static_cast<float>(i % 97)));
        for (uint32_t i = 0; i < 16; ++i) e.cbuf[3].push_back(u(0.01f * static_cast<float>(i)));
        Opts op;
        op.tol = 1e-5f;
        run_fs((std::string("fs uniforms ") + std::to_string(n)).c_str(), m, key_rts(), e, op);
    }
}

void t_fs_swizzle_alias() {
    // destination components read by later components of the same instruction
    sh::Module m = fs_module();
    const uint32_t a = m.input(sh::Sem::kGeneric, 0);
    const uint32_t o = m.output(sh::Sem::kColor, 0);
    const uint32_t t = m.temp();
    m.emit(Op::kMov, D(t), I(a));
    m.emit(Op::kMov, D(t, 0xb), R(t, sh::swz(1, 3, 0, 0)));
    m.emit(Op::kAdd, D(t, 0x7), R(t, sh::swz(2, 0, 1, 3)), R(t, sh::swz(3, 3, 0, 1)));
    m.emit(Op::kMov, O(o), R(t));
    Env e;
    run_fs("fs swizzle alias", m, key_rts(), e);
}

void t_fs_arrays() {
    sh::Module m = fs_module();
    const uint32_t a = m.input(sh::Sem::kGeneric, 0);
    const uint32_t fc = m.input(sh::Sem::kFragCoord, 0);
    const uint32_t o = m.output(sh::Sem::kColor, 0), o1 = m.output(sh::Sem::kColor, 1);
    const uint32_t arr = m.temp(4), idx = m.temp(), t = m.temp();
    m.array(arr, 4);
    for (uint32_t i = 0; i < 4; ++i) m.emit(Op::kMul, D(arr + i), I(a), sh::msrc(m.imm_f(float(i), float(i + 1), 2.0f, -1.0f)));
    m.emit(Op::kF2I, D(idx), I(fc));
    m.emit(Op::kIAdd, D(idx, 0x2), R(idx, sh::swz_rep(0)), sh::msrc(m.imm_u(0, 0xfffffffeu, 0, 0)));
    sh::Src s = R(arr);
    s.rel = idx, s.rel_comp = 0;
    m.emit(Op::kMov, D(t), s);
    sh::Dst d = D(arr, 0x5);
    d.rel = idx, d.rel_comp = 1;
    m.emit(Op::kMov, d, sh::msrc(m.imm_f(-7, -8, -9, -10)));
    s.rel_comp = 1;
    m.emit(Op::kAdd, D(t, 0xc), R(t), s);
    m.emit(Op::kMov, O(o), R(t));
    m.emit(Op::kAdd, O(o1), R(arr + 1), R(arr + 2));
    Env e;
    Opts op;
    op.mutations = 40;
    run_fs("fs arrays", m, key_rts(2), e, op);
}

// Gradients (cube maps by the LOD of nir lower_gradient_cube_map), gathers, LOD queries and texel offsets of
// sampled lookups, also with the sampler LOD bias
void t_fs_tex_ops() {
    using T = sh::TexTarget;
    struct Case {
        const char* name;
        Op op;
        T target;
        int gather = -1;  // Tg4 component immediate
        bool offset = false;
        float bias = 0.0f;
        float tol = 1e-5f;
    };
    const Case cs[] = {
        {"txd 2d", Op::kTxd, T::k2D}, {"txd 1d", Op::kTxd, T::k1D}, {"txd 3d", Op::kTxd, T::k3D},
        {"txd 2d array", Op::kTxd, T::k2DArray}, {"txd shadow 2d", Op::kTxd, T::kShadow2D},
        {"txd 2d bias", Op::kTxd, T::k2D, -1, false, 1.5f, 1e-4f}, {"txd 2d offset", Op::kTxd, T::k2D, -1, true},
        {"txd cube", Op::kTxd, T::kCube, -1, false, 0.0f, 3e-3f}, {"txd cube array", Op::kTxd, T::kCubeArray, -1, false, 0.0f, 3e-3f},
        {"txd shadow cube bias", Op::kTxd, T::kShadowCube, -1, false, -0.5f, 3e-3f},
        {"tg4 2d g", Op::kTg4, T::k2D, 1}, {"tg4 2d a", Op::kTg4, T::k2D, 3}, {"tg4 2d array r", Op::kTg4, T::k2DArray, 0},
        {"tg4 cube b", Op::kTg4, T::kCube, 2}, {"tg4 shadow 2d", Op::kTg4, T::kShadow2D, 0},
        {"tg4 shadow cube array", Op::kTg4, T::kShadowCubeArray},
        {"tg4 2d bias ignored", Op::kTg4, T::k2D, 1, false, 2.0f},
        {"lodq 2d", Op::kLodq, T::k2D}, {"lodq cube", Op::kLodq, T::kCube}, {"lodq 2d array bias", Op::kLodq, T::k2DArray, -1, false, 0.75f},
        {"tex 2d offset", Op::kTex, T::k2D, -1, true}, {"txb 3d offset", Op::kTxb, T::k3D, -1, true},
        {"txl 2d array offset", Op::kTxl, T::k2DArray, -1, true}, {"tex shadow 2d offset", Op::kTex, T::kShadow2D, -1, true},
        {"tex 1d offset bias", Op::kTex, T::k1D, -1, true, -1.25f},
    };
    for (const Case& c : cs) {
        sh::Module m = fs_module();
        const uint32_t a = m.input(sh::Sem::kGeneric, 0);
        const uint32_t b = m.input(sh::Sem::kGeneric, 1, sh::Interp::kFlat);
        const uint32_t o = m.output(sh::Sem::kColor, 0);
        const uint32_t t = m.temp(), q = m.temp(), r = m.temp();
        m.sampler(3, c.target);
        m.emit(Op::kMul, D(t), I(a), sh::msrc(m.imm_f(1.0f, 2.0f, 1.5f, 3.0f)));
        m.emit(Op::kAdd, D(t, 0x8), sh::abs(R(t)), sh::msrc(m.imm_f(0, 0, 0, 1.0f)));
        m.emit(Op::kMul, D(q), I(b, sh::swz(2, 3, 0, 1)), sh::msrc(m.imm_f(0.25f, -0.5f, 0.125f, 0.75f)));
        m.emit(Op::kMul, D(r), I(a, sh::swz(1, 0, 3, 2)), sh::msrc(m.imm_f(-0.0625f, 0.5f, 0.25f, 1.0f)));
        sh::Src s1, s2;
        if (c.op == Op::kTxd) s1 = R(q), s2 = R(r);
        else if (c.op == Op::kTg4 && c.gather >= 0) s1 = sh::msrc(m.imm_u(uint32_t(c.gather), 0, 0, 0));
        else if (c.op == Op::kTxb || c.op == Op::kTxl || c.target == T::kShadowCubeArray) s1 = R(q);
        sh::Inst& in = m.emit(c.op, O(o), R(t), s1, s2);
        in.unit = 3, in.target = c.target;
        static const int8_t kOff[3] = {3, -8, 7};
        const uint32_t axes = c.target == T::k1D ? 1 : c.target == T::k3D ? 3 : 2;
        for (uint32_t k = 0; c.offset && k < axes; ++k) in.offset[k] = kOff[k];
        Key k = key_rts();
        Env e;
        if (c.bias != 0.0f) k.lod_bias = 1u << 3, e.lod_bias[3] = c.bias;
        Opts op;
        op.tol = c.tol;
        op.mutations = c.op == Op::kTxd && c.target == T::kCube ? 40 : 0;
        run_fs((std::string("fs ") + c.name).c_str(), m, k, e, op);
    }
}

// Storage buffers: loads and stores of dwords inside, misaligned and out-of-range ones read 0 and are dropped
// mode 0 plain, 1 discard and helpers, 2 early tests with discard, 3 depth function NEVER
void t_fs_storage(uint32_t mode) {
    const bool kill = mode == 1 || mode == 2;
    sh::Module m = fs_module();
    m.early_depth = mode == 2;
    const uint32_t a = m.input(sh::Sem::kGeneric, 0);
    const uint32_t o = m.output(sh::Sem::kColor, 0);
    const uint32_t t = m.temp(), v = m.temp(), w = m.temp();
    m.sbuf(1, false);
    m.sbuf(2, true);
    // byte addresses 0 .. ~80, every fourth lane misaligned by 2
    m.emit(Op::kMul, D(t), sh::abs(I(a)), sh::msrc(m.imm_f(24.0f, 24.0f, 24.0f, 24.0f)));
    m.emit(Op::kF2I, D(t), R(t));
    m.emit(Op::kAnd, D(t), R(t), sh::msrc(m.imm_u(~3u, ~3u, ~1u, ~3u)));
    sh::Inst& ld = m.emit(Op::kLdG, D(v), R(t, sh::swz_rep(0)));
    ld.unit = 1;
    sh::Inst& ld2 = m.emit(Op::kLdG, D(w, 0x3), R(t, sh::swz_rep(2)));
    ld2.unit = 1;
    m.emit(Op::kAdd, D(v, 0x3), R(v), R(w));
    // stores 16 bytes apart per pixel: no two lanes write one dword
    const uint32_t fc = m.input(sh::Sem::kFragCoord, 0), sa = m.temp();
    m.emit(Op::kMad, D(sa, 0x1), I(fc, sh::swz_rep(1)), sh::msrc(m.imm_f(8, 8, 8, 8)), I(fc, sh::swz_rep(0)));
    m.emit(Op::kAdd, D(sa, 0x1), R(sa), sh::msrc(m.imm_f(-4.5f, 0, 0, 0)));
    m.emit(Op::kF2I, D(sa, 0x1), R(sa));
    m.emit(Op::kIMul, D(sa, 0x1), R(sa), sh::msrc(m.imm_u(16, 0, 0, 0)));
    if (kill) {
        const uint32_t c = m.temp();
        m.emit(Op::kSlt, D(c), I(a), sh::msrc(m.imm_f(0, 0, 0, 0)));
        m.emit(Op::kKill, {}, sh::rsrc(c, sh::swz_rep(1)));
    }
    sh::Dst none;
    none.mask = 0xb;
    sh::Inst& st = m.emit(Op::kStG, none, R(sa, sh::swz_rep(0)), R(v));
    st.unit = 2;
    m.emit(Op::kMov, O(o), R(v));
    Env e;
    for (uint32_t i = 0; i < 16; ++i) e.sbuf[1].push_back(u(0.5f * float(i) - 3.0f));
    e.sbuf[2].assign(34, 0xa5a5a5a5u);
    Opts op;
    op.mutations = 60;
    op.helpers = mode == 1 ? 0x1248u : 0;
    Key k = key_rts();
    k.depth_never = mode == 3;
    const char* names[] = {"fs storage buffers", "fs storage buffers discard", "fs storage buffers early", "fs storage buffers never"};
    run_fs(names[mode], m, k, e, op);
}

void t_fs_tex() {
    using T = sh::TexTarget;
    struct Case {
        const char* name;
        Op op;
        T target;
    };
    const Case cs[] = {
        {"tex 2d", Op::kTex, T::k2D}, {"tex 1d", Op::kTex, T::k1D}, {"tex 3d", Op::kTex, T::k3D},
        {"tex cube", Op::kTex, T::kCube}, {"tex 2d array", Op::kTex, T::k2DArray}, {"tex 1d array", Op::kTex, T::k1DArray},
        {"tex cube array", Op::kTex, T::kCubeArray}, {"tex shadow 2d", Op::kTex, T::kShadow2D},
        {"tex shadow cube", Op::kTex, T::kShadowCube}, {"tex shadow 2d array", Op::kTex, T::kShadow2DArray},
        {"txb 2d", Op::kTxb, T::k2D}, {"txl 2d array", Op::kTxl, T::k2DArray}, {"txp 2d", Op::kTxp, T::k2D},
        {"txp shadow 2d", Op::kTxp, T::kShadow2D}, {"txl shadow cube array", Op::kTxl, T::kShadowCubeArray},
        {"txf 2d", Op::kTxf, T::k2D}, {"txf 2d array", Op::kTxf, T::k2DArray}, {"txs 2d", Op::kTxs, T::k2D},
        {"txs 3d", Op::kTxs, T::k3D}, {"txs 2d array", Op::kTxs, T::k2DArray}, {"txs 1d array", Op::kTxs, T::k1DArray},
        {"txs cube", Op::kTxs, T::kCube}, {"txf 2d ms", Op::kTxf, T::k2DMS}, {"txf 2d ms array", Op::kTxf, T::k2DMSArray},
        {"txs 2d ms", Op::kTxs, T::k2DMS}, {"txs 2d ms array", Op::kTxs, T::k2DMSArray},
    };
    for (const Case& c : cs) {
        sh::Module m = fs_module();
        const uint32_t a = m.input(sh::Sem::kGeneric, 0);
        const uint32_t b = m.input(sh::Sem::kGeneric, 1, sh::Interp::kFlat);
        const uint32_t o = m.output(sh::Sem::kColor, 0);
        const uint32_t t = m.temp(), q = m.temp();
        m.sampler(3, c.target, c.op == Op::kTxf || c.op == Op::kTxs ? sh::TexRet::kInt : sh::TexRet::kFloat);
        m.emit(Op::kMul, D(t), I(a), sh::msrc(m.imm_f(1.0f, 2.0f, 1.5f, 3.0f)));
        m.emit(Op::kAdd, D(t, 0x8), sh::abs(R(t)), sh::msrc(m.imm_f(0, 0, 0, 1.0f)));
        if (c.op == Op::kTxf || c.op == Op::kTxs) {
            m.emit(Op::kMul, D(t), R(t), sh::msrc(m.imm_f(4.0f, 4.0f, 4.0f, 2.0f)));
            m.emit(Op::kF2I, D(t), sh::abs(R(t)));
        }
        if (c.op == Op::kTxs) m.emit(Op::kAnd, D(t, 0x1), R(t), sh::msrc(m.imm_u(7, 7, 7, 7)));
        m.emit(Op::kMov, D(q), I(b, sh::swz(2, 3, 0, 1)));
        if (c.op == Op::kTxf) m.emit(Op::kAnd, D(q, 0x1), sh::msrc(m.imm_u(3, 3, 3, 3)), R(t, sh::swz_rep(2)));
        sh::Inst& in = m.emit(c.op, O(o), R(t), c.op == Op::kTxb || c.op == Op::kTxl || c.op == Op::kTxf ? R(q) : sh::Src{});
        in.unit = 3, in.target = c.target;
        if (c.op == Op::kTxf && !sh::is_ms(c.target)) in.offset[0] = 2, in.offset[1] = -3;
        Env e;
        Opts op;
        op.tol = 1e-5f;
        op.is_float = c.op != Op::kTxf && c.op != Op::kTxs;
        run_fs((std::string("fs ") + c.name).c_str(), m, key_rts(), e, op);
    }
    // partial write mask, two units
    sh::Module m = fs_module();
    const uint32_t a = m.input(sh::Sem::kGeneric, 0);
    const uint32_t o = m.output(sh::Sem::kColor, 0);
    const uint32_t t = m.temp();
    m.sampler(0, T::k2D);
    m.sampler(5, T::k2D);
    sh::Inst& i0 = m.emit(Op::kTex, D(t, 0x5), I(a));
    i0.unit = 0;
    sh::Inst& i1 = m.emit(Op::kTex, D(t, 0xa), I(a, sh::swz(1, 0, 2, 3)));
    i1.unit = 5;
    m.emit(Op::kMov, O(o), R(t));
    Env e;
    Opts om;
    om.mutations = 30;
    run_fs("fs tex masks", m, key_rts(), e, om);
    // Buffer textures: indices across rows of the 2D view, past the end and negative; the size query
    sh::Module mf = fs_module();
    const uint32_t fc = mf.input(sh::Sem::kFragCoord, 0);
    const uint32_t of = mf.output(sh::Sem::kColor, 0), of1 = mf.output(sh::Sem::kColor, 1), tf = mf.temp(), lf = mf.temp();
    mf.sampler(2, T::kBuffer, sh::TexRet::kUint);
    mf.emit(Op::kF2I, D(tf, 0x3), I(fc));
    mf.emit(Op::kIMul, D(tf, 0x1), R(tf), sh::msrc(mf.imm_u(5461, 0, 0, 0)));
    mf.emit(Op::kIMul, D(tf, 0x2), R(tf), sh::msrc(mf.imm_u(0, 3, 0, 0)));
    mf.emit(Op::kIAdd, D(tf, 0x1), R(tf), R(tf, sh::swz_rep(1)));
    mf.emit(Op::kIAdd, D(tf, 0x1), R(tf), sh::msrc(mf.imm_u(~1u, 0, 0, 0)));
    mf.emit(Op::kAnd, D(lf, 0x1), R(tf, sh::swz_rep(1)), sh::msrc(mf.imm_u(1, 0, 0, 0)));
    sh::Inst& bf = mf.emit(Op::kTxf, O(of), R(tf, sh::swz_rep(0)), sh::msrc(mf.imm_u(0, 0, 0, 0)));
    bf.unit = 2, bf.target = T::kBuffer;
    sh::Inst& bs = mf.emit(Op::kTxs, O(of1), R(lf, sh::swz_rep(0)));
    bs.unit = 2, bs.target = T::kBuffer;
    Env eb;
    eb.tex[2] = {32767, 1, 1, 1, 1}; // the lane at 32767 just outside
    eb.texbuf[2] = {3, {0, 0, 0, 1}};
    Opts ob;
    ob.is_float = false;
    ob.mutations = 40;
    run_fs("fs tex buffer", mf, key_rts(2), eb, ob);
    // a float view: outside reads 1.0 where the swizzle selects one
    sh::Module mg = fs_module();
    const uint32_t ag = mg.input(sh::Sem::kGeneric, 0, sh::Interp::kFlat);
    const uint32_t og = mg.output(sh::Sem::kColor, 0), tg = mg.temp();
    mg.sampler(0, T::kBuffer);
    mg.emit(Op::kMul, D(tg, 0x1), sh::abs(I(ag)), sh::msrc(mg.imm_f(40.0f, 0, 0, 0)));
    mg.emit(Op::kF2I, D(tg, 0x1), R(tg));
    sh::Inst& gf = mg.emit(Op::kTxf, O(og, 0xb), R(tg, sh::swz_rep(0)), sh::msrc(mg.imm_u(0, 0, 0, 0)));
    gf.unit = 0, gf.target = T::kBuffer;
    Env eg;
    eg.tex[0] = {50, 1, 1, 1, 1};
    eg.texbuf[0] = {0, {0, u(1.0f), 0, u(1.0f)}};
    Opts og2;
    og2.tol = 0.0f;
    og2.mutations = 20;
    run_fs("fs tex buffer float", mg, key_rts(), eg, og2);
}

void t_fs_builtins() {
    sh::Module m = fs_module();
    const uint32_t fc = m.input(sh::Sem::kFragCoord, 0);
    const uint32_t ff = m.input(sh::Sem::kFrontFace, 0);
    const uint32_t a = m.input(sh::Sem::kGeneric, 0);
    const uint32_t o = m.output(sh::Sem::kColor, 0), o1 = m.output(sh::Sem::kColor, 1), z = m.output(sh::Sem::kDepth, 0, 0x1);
    const uint32_t t = m.temp();
    m.emit(Op::kMov, O(o), I(fc));
    m.emit(Op::kSel, O(o1, 0x3), sh::isrc(ff, sh::swz_rep(0)), I(a), sh::neg(I(a)));
    m.emit(Op::kMul, D(t), I(a), I(a));
    m.emit(Op::kDdx, O(o1, 0x4), R(t, sh::swz_rep(0)));
    m.emit(Op::kDdy, O(o1, 0x8), R(t, sh::swz_rep(1)));
    m.emit(Op::kMul, O(z, 0x1), I(fc, sh::swz_rep(2)), sh::msrc(m.imm_f(0.5f, 0.5f, 0.5f, 0.5f)));
    Env e;
    Opts op;
    op.back = 0x5a5a;
    op.mutations = 40;
    run_fs("fs builtins", m, key_rts(2), e, op);
}

void t_fs_multi_rt() {
    sh::Module m = fs_module();
    const uint32_t a = m.input(sh::Sem::kGeneric, 0);
    const uint32_t o = m.output(sh::Sem::kColor, 0);
    m.color0_all = true;
    m.emit(Op::kMul, O(o), I(a), I(a, sh::swz(3, 2, 1, 0)));
    Env e;
    run_fs("fs color0 all", m, key_rts(4), e);
    sh::Module m2 = fs_module();
    const uint32_t a2 = m2.input(sh::Sem::kGeneric, 0);
    for (uint32_t i = 0; i < 8; ++i) {
        const uint32_t oo = m2.output(sh::Sem::kColor, static_cast<uint8_t>(i));
        m2.emit(Op::kAdd, O(oo), I(a2), sh::msrc(m2.imm_f(float(i), float(i) * 2, 1, 0)));
    }
    run_fs("fs 8 rts", m2, key_rts(8), e);
}

void t_fs_pressure() {
    // many values live at once: within the register file, and beyond it spilled to the stack
    for (uint32_t n : {28u, 40u, 90u}) {
        sh::Module m = fs_module();
        const uint32_t a = m.input(sh::Sem::kGeneric, 0);
        const uint32_t o = m.output(sh::Sem::kColor, 0);
        const uint32_t t = m.temp(n), s = m.temp();
        for (uint32_t i = 0; i < n; ++i) m.emit(Op::kMul, D(t + i), I(a), sh::msrc(m.imm_f(float(i), float(i) + 0.5f, -float(i), 2.0f)));
        m.emit(Op::kMov, D(s), R(t));
        for (uint32_t i = 1; i < n; ++i) m.emit(Op::kAdd, D(s), R(s), R(t + i, sh::swz(1, 2, 3, 0)));
        m.emit(Op::kMov, O(o), R(s));
        Env e;
        Opts op;
        op.tol = 1e-6f;
        op.scratch = n > 28;
        op.mutations = n == 40 ? 60 : 0;
        run_fs(n == 28 ? "fs pressure" : n == 40 ? "fs pressure spilled" : "fs pressure spilled 90", m, key_rts(), e, op);
    }
    // spilled values across a loop, an if with discard and texture results
    sh::Module m = fs_module();
    const uint32_t a = m.input(sh::Sem::kGeneric, 0);
    const uint32_t o = m.output(sh::Sem::kColor, 0);
    constexpr uint32_t n = 36;
    const uint32_t t = m.temp(n), s = m.temp(), c = m.temp(), x = m.temp();
    m.sampler(0, sh::TexTarget::k2D);
    for (uint32_t i = 0; i < n; ++i) m.emit(Op::kMad, D(t + i), I(a), sh::msrc(m.imm_f(float(i), 0.25f, -float(i), 1.5f)), I(a, sh::swz(3, 2, 1, 0)));
    m.emit(Op::kMov, D(c, 0x1), sh::msrc(m.imm_u(0, 0, 0, 0)));
    m.emit(Op::kMov, D(s), R(t + n - 1));
    m.emit(Op::kLoop);
    m.emit(Op::kIGe, D(x, 0x1), X(c), sh::msrc(m.imm_u(3, 3, 3, 3)));
    m.emit(Op::kIf, {}, X(x));
    m.emit(Op::kBreak);
    m.emit(Op::kEndIf);
    for (uint32_t i = 0; i < n; i += 5) m.emit(Op::kMad, D(s), R(s), sh::msrc(m.imm_f(0.5f, 0.5f, 0.5f, 0.5f)), R(t + i));
    m.emit(Op::kIAdd, D(c, 0x1), X(c), sh::msrc(m.imm_u(1, 1, 1, 1)));
    m.emit(Op::kEndLoop);
    sh::Inst& tx = m.emit(Op::kTex, D(x), I(a));
    tx.unit = 0, tx.target = sh::TexTarget::k2D;
    m.emit(Op::kSlt, D(c, 0x1), R(x, sh::swz_rep(0)), sh::msrc(m.imm_f(-100.0f, 0, 0, 0)));
    m.emit(Op::kIf, {}, X(c));
    m.emit(Op::kKill);
    m.emit(Op::kEndIf);
    for (uint32_t i = 0; i < n; ++i) m.emit(Op::kAdd, D(s), R(s), R(t + i, sh::swz(2, 3, 0, 1)));
    m.emit(Op::kAdd, O(o), R(s), R(x));
    Env e;
    Opts op;
    op.tol = 1e-5f;
    op.scratch = 1;
    op.mutations = 60;
    run_fs("fs pressure spilled control flow", m, key_rts(), e, op);
}

void t_vs_points() {
    // point size output under 1 and above, with and without a fixed size; no output: the fixed size
    for (int k = 0; k < 3; ++k) {
        sh::Module m;
        m.stage = sh::Stage::kVertex;
        const uint32_t a0 = m.input(sh::Sem::kGeneric, 0);
        const uint32_t p = m.output(sh::Sem::kPosition, 0);
        m.emit(Op::kMov, O(p), I(a0));
        if (k < 2) {
            const uint32_t ps = m.output(sh::Sem::kPointSize, 0, 0x1);
            m.emit(Op::kMul, O(ps), I(a0, sh::swz_rep(1)), sh::msrc(m.imm_f(3, 3, 3, 3)));
        }
        Key key;
        key.attribs[0].used = true, key.attribs[0].stride = 16;
        key.points = true;
        Env e;
        e.fixed_point_size = k == 1 ? 6.0f : 0.0f;
        Opts op;
        op.mutations = k == 0 ? 30 : 0;
        run_vs(k == 0 ? "vs points" : k == 1 ? "vs points fixed size" : "vs points without size", m, key, e, op);
    }
}

void t_alpha_coverage() {
    // alpha x - 1 over the quad: -0.5, 0.5, 1.5, 2.5; NaN in the lanes of row 1; with a shader discard too
    for (int k = 0; k < 3; ++k) {
        sh::Module m = fs_module();
        const uint32_t fc = m.input(sh::Sem::kFragCoord, 0);
        const uint32_t a = m.input(sh::Sem::kGeneric, 0);
        const uint32_t o = m.output(sh::Sem::kColor, 0), o1 = m.output(sh::Sem::kColor, 1);
        const uint32_t t = m.temp(), c = m.temp();
        m.emit(Op::kMov, D(t), I(a));
        m.emit(Op::kAdd, D(t, 0x8), I(fc, sh::swz_rep(0)), sh::msrc(m.imm_f(-1, -1, -1, -1)));
        if (k == 1) {
            // row 1 (y 1.5 truncated) selects a NaN
            m.emit(Op::kF2I, D(c, 0x1), I(fc, sh::swz_rep(1)));
            m.emit(Op::kSel, D(t, 0x8), R(c, sh::swz_rep(0)), sh::msrc(m.imm_u(0x7fc00000u, 0x7fc00000u, 0x7fc00000u, 0x7fc00000u)), R(t));
        }
        if (k == 2) {
            m.emit(Op::kSlt, D(c), I(a, sh::swz_rep(1)), sh::msrc(m.imm_f(0, 0, 0, 0)));
            m.emit(Op::kKill, {}, X(c));
        }
        m.emit(Op::kMov, O(o), R(t));
        m.emit(Op::kMul, O(o1), R(t), sh::msrc(m.imm_f(2, 2, 2, 2)));
        Key key = key_rts(2);
        key.alpha_to_coverage = true;
        key.alpha_to_one = k != 1;
        Env e;
        Opts op;
        op.tol = 1e-6f;
        op.mutations = k == 0 ? 30 : 0;
        run_fs(k == 0 ? "fs alpha to coverage and one" : k == 1 ? "fs alpha to coverage nan" : "fs alpha to coverage discard", m, key, e, op);
    }
}

void t_clip_distances() {
    // two clip distance outputs, planes 0, 2 and 5 enabled: 1 and 3 read 0, 4 too (index 1, x)
    for (uint8_t planes : {uint8_t(0x25), uint8_t(0x01), uint8_t(0x80)}) {
        sh::Module m;
        m.stage = sh::Stage::kVertex;
        const uint32_t a0 = m.input(sh::Sem::kGeneric, 0);
        const uint32_t p = m.output(sh::Sem::kPosition, 0), v0 = m.output(sh::Sem::kGeneric, 0);
        const uint32_t c0 = m.output(sh::Sem::kClipDist, 0), c1 = m.output(sh::Sem::kClipDist, 1);
        m.emit(Op::kMov, O(p), I(a0));
        m.emit(Op::kMul, O(c0), I(a0, sh::swz(3, 2, 1, 0)), sh::msrc(m.imm_f(1, -1, 2, -2)));
        m.emit(Op::kAdd, O(c1), I(a0), sh::msrc(m.imm_f(0.5f, -0.5f, 1, -1)));
        m.emit(Op::kMov, O(v0), I(a0, sh::swz(1, 1, 0, 0)));
        Key k;
        k.attribs[0].used = true, k.attribs[0].stride = 16;
        k.clip_planes = planes;
        Env e;
        Opts op;
        op.mutations = planes == 0x25 ? 30 : 0;
        run_vs(planes == 0x25 ? "vs clip distances" : planes == 1 ? "vs clip distance 0" : "vs clip distance 7", m, k, e, op);
    }
}

// Cull distances: the vertex shader's flags (NaN and negative 0.0, -0 and positive 1.0) and the fragment shader's
// discard where every coefficient of a masked flag is 0
void t_cull_distances() {
    {
        sh::Module m;
        m.stage = sh::Stage::kVertex;
        const uint32_t a0 = m.input(sh::Sem::kGeneric, 0);
        const uint32_t p = m.output(sh::Sem::kPosition, 0), v0 = m.output(sh::Sem::kGeneric, 0);
        const uint32_t c0 = m.output(sh::Sem::kCullDist, 0), c1 = m.output(sh::Sem::kCullDist, 1);
        m.outputs[c1].mask = 0x3;
        m.outputs[c0].interp = m.outputs[c1].interp = sh::Interp::kNoPerspective;
        const uint32_t t = m.temp();
        m.emit(Op::kMov, O(p), I(a0));
        m.emit(Op::kMul, O(c0), I(a0, sh::swz(3, 2, 1, 0)), sh::msrc(m.imm_f(1, -1, 0, -2)));
        m.emit(Op::kMul, D(t), I(a0), sh::msrc(m.imm_f(-1, -1, -1, -1)));
        m.emit(Op::kSqrt, O(c1, 0x1), R(t, sh::swz_rep(0)));
        m.emit(Op::kMul, O(c1, 0x2), I(a0, sh::swz_rep(1)), sh::msrc(m.imm_f(0, -0.0f, 0, 0)));
        m.emit(Op::kMov, O(v0), I(a0, sh::swz(1, 1, 0, 0)));
        Key k;
        k.attribs[0].used = true, k.attribs[0].stride = 16;
        k.cull_mask = 0x3f;
        sh::Io g, cd, f2, f3;
        g.sem = sh::Sem::kGeneric;
        cd.sem = sh::Sem::kCullDist, cd.interp = sh::Interp::kNoPerspective;
        f2 = cd, f2.index = 2, f3 = cd, f3.index = 3;
        (void)k.link.push(g), (void)k.link.push(cd), (void)k.link.push(f2), (void)k.link.push(f3);
        Env e;
        Opts op;
        op.mutations = 40;
        run_vs("vs cull distances", m, k, e, op);
    }
    {
        sh::Module m;
        m.stage = sh::Stage::kFragment;
        const uint32_t g = m.input(sh::Sem::kGeneric, 0), cd = m.input(sh::Sem::kCullDist, 0);
        m.inputs[cd].interp = sh::Interp::kNoPerspective;
        const uint32_t o = m.output(sh::Sem::kColor, 0);
        m.emit(Op::kAdd, O(o), I(g), I(cd));
        Key k = key_rts();
        k.cull_mask = 0x31;
        sh::Io gl, cl, f2, f3;
        gl.sem = sh::Sem::kGeneric;
        cl.sem = sh::Sem::kCullDist, cl.interp = sh::Interp::kNoPerspective;
        f2 = cl, f2.index = 2, f3 = cl, f3.index = 3;
        (void)k.link.push(gl), (void)k.link.push(cl), (void)k.link.push(f2), (void)k.link.push(f3);
        Env e;
        const uint32_t one = u(1.0f);
        for (auto& c : e.cull_coef) c.assign(kLanes, {0, 0, one});
        e.cull_coef[0][1] = e.cull_coef[0][5] = {0, 0, 0};     // culled by flag 0
        e.cull_coef[2][3] = {0, 0, 0};                         // flag 2 is not tested
        e.cull_coef[4][2] = {0, one, 0};                       // a slope: some vertex has 1
        e.cull_coef[4][6] = {one, 0, 0};
        e.cull_coef[4][7] = {0, 0, 0};                         // culled by flag 4
        e.cull_coef[5][9] = {0x80000000u, 0, 0x80000000u};     // -0 is 0: culled by flag 5
        e.cull_coef[5][11] = {0, 0, 0x80000000u | one};        // -1 is not
        Opts op;
        op.mutations = 50;
        run_fs("fs cull distances", m, k, e, op);
    }
}

void t_lod_bias() {
    // sampler LOD bias on unit 2 with implicit, biased and explicit LODs; unit 0 without bias
    for (Op op : {Op::kTex, Op::kTxb, Op::kTxl, Op::kTxf}) {
        sh::Module m = fs_module();
        const uint32_t a = m.input(sh::Sem::kGeneric, 0);
        const uint32_t o = m.output(sh::Sem::kColor, 0), o1 = m.output(sh::Sem::kColor, 1);
        const uint32_t t = m.temp(), q = m.temp();
        const bool txf = op == Op::kTxf;
        m.sampler(2, sh::TexTarget::k2D, txf ? sh::TexRet::kInt : sh::TexRet::kFloat);
        m.sampler(0, sh::TexTarget::k2D);
        if (txf) m.emit(Op::kF2I, D(t), sh::abs(I(a)));
        else m.emit(Op::kMov, D(t), I(a));
        m.emit(Op::kMul, D(q), I(a, sh::swz(2, 3, 0, 1)), sh::msrc(m.imm_f(3, 3, 3, 3)));
        if (txf) m.emit(Op::kAnd, D(q, 0x1), sh::msrc(m.imm_u(3, 3, 3, 3)), R(t, sh::swz_rep(2)));
        sh::Inst& i0 = m.emit(op, O(o), R(t), op == Op::kTex ? sh::Src{} : R(q));
        i0.unit = 2, i0.target = sh::TexTarget::k2D;
        sh::Inst& i1 = m.emit(Op::kTex, O(o1), R(t));
        i1.unit = 0, i1.target = sh::TexTarget::k2D;
        Key k = key_rts(2);
        k.lod_bias = 1u << 2;
        Env e;
        e.lod_bias[2] = -1.75f;
        Opts op_;
        op_.tol = 1e-5f;
        op_.is_float = !txf;
        op_.mutations = op == Op::kTxl ? 30 : 0;
        const char* n = op == Op::kTex ? "fs lod bias tex" : op == Op::kTxb ? "fs lod bias txb" : op == Op::kTxl ? "fs lod bias txl" : "fs lod bias txf";
        run_fs(n, m, k, e, op_);
    }
    sh::Module m;
    m.stage = sh::Stage::kVertex;
    const uint32_t a0 = m.input(sh::Sem::kGeneric, 0);
    const uint32_t p = m.output(sh::Sem::kPosition, 0), v0 = m.output(sh::Sem::kGeneric, 0);
    m.sampler(1, sh::TexTarget::k2D);
    m.emit(Op::kMov, O(p), I(a0));
    sh::Inst& tx = m.emit(Op::kTex, O(v0), I(a0));
    tx.unit = 1, tx.target = sh::TexTarget::k2D;
    Key k;
    k.attribs[0].used = true, k.attribs[0].stride = 16;
    k.lod_bias = 1u << 1;
    Env e;
    e.vs = true;
    e.lod_bias[1] = 2.5f;
    Opts op;
    op.tol = 1e-5f;
    run_vs("vs lod bias", m, k, e, op);
}

void t_vs_pressure() {
    sh::Module m;
    m.stage = sh::Stage::kVertex;
    const uint32_t a0 = m.input(sh::Sem::kGeneric, 0);
    const uint32_t vid = m.input(sh::Sem::kVertexId, 0);
    const uint32_t p = m.output(sh::Sem::kPosition, 0), v0 = m.output(sh::Sem::kGeneric, 0);
    constexpr uint32_t n = 44;
    const uint32_t t = m.temp(n), s = m.temp(), f = m.temp();
    m.emit(Op::kI2F, D(f), sh::isrc(vid, sh::swz_rep(0)));
    for (uint32_t i = 0; i < n; ++i) m.emit(Op::kMad, D(t + i), I(a0), sh::msrc(m.imm_f(float(i), 0.5f, 1.0f / float(i + 1), -2.0f)), R(f));
    m.emit(Op::kMov, D(s), R(t + 3));
    for (uint32_t i = 0; i < n; ++i) m.emit(Op::kAdd, D(s), R(s), R(t + n - 1 - i, sh::swz(3, 1, 0, 2)));
    m.emit(Op::kMov, O(p), R(s));
    m.emit(Op::kMul, O(v0), R(t), R(t + n - 1));
    Key k;
    k.attribs[0].used = true, k.attribs[0].stride = 16;
    Env e;
    Opts op;
    op.tol = 1e-5f;
    op.scratch = 1;
    run_vs("vs pressure spilled", m, k, e, op);
}

// Early fragment tests with discard, a depth output and alpha to coverage: colour masked, depth ignored
void t_fs_early() {
    for (uint32_t v = 0; v < 2; ++v) {
        sh::Module m = fs_module();
        m.early_depth = true;
        const uint32_t a = m.input(sh::Sem::kGeneric, 0);
        const uint32_t o = m.output(sh::Sem::kColor, 0), z = m.output(sh::Sem::kDepth, 0);
        const uint32_t c = m.temp();
        m.emit(Op::kSlt, D(c), I(a), sh::msrc(m.imm_f(0, 0, 0, 0)));
        if (!v) m.emit(Op::kKill, {}, sh::rsrc(c, sh::swz_rep(2)));
        m.emit(Op::kMov, O(o), I(a));
        m.emit(Op::kMov, O(z), sh::abs(I(a)));
        Key k = key_rts();
        k.alpha_to_coverage = v == 1;
        Env e;
        Opts op;
        op.mutations = 40;
        run_fs(v ? "fs early tests a2c" : "fs early tests discard", m, k, e, op);
    }
}

// Images of every target: loads with texels outside, stores and atomics at per-lane coordinates of a lane id
// kind: 0 fragment, 1 vertex, 2 compute shader (results into storage buffer 0)
void t_images(sh::TexTarget tg, bool slice, sh::AtomOp aop, bool flt_atom, int kind, int mutations, const char* name,
              bool big = false) {
    using T = sh::TexTarget;
    const bool vs = kind == 1, cs = kind == 2;
    sh::Module m;
    m.stage = cs ? sh::Stage::kCompute : vs ? sh::Stage::kVertex : sh::Stage::kFragment;
    if (cs) m.local_size[0] = 16;
    const uint32_t fc = cs ? m.input(sh::Sem::kLocalIndex, 0) : vs ? m.input(sh::Sem::kVertexId, 0) : m.input(sh::Sem::kFragCoord, 0);
    const uint32_t o = cs ? 0 : vs ? m.output(sh::Sem::kPosition, 0) : m.output(sh::Sem::kColor, 0);
    const uint32_t a = m.temp(), id = m.temp(), c0 = m.temp(), c1 = m.temp(), c2 = m.temp(), v = m.temp(), w = m.temp();
    m.image(0, tg, flt_atom ? sh::TexRet::kFloat : sh::TexRet::kUint, false);
    m.image(1, tg, sh::TexRet::kUint, true);
    m.image(2, tg, flt_atom ? sh::TexRet::kFloat : sh::TexRet::kUint, true);
    // id 0 .. 15 per lane
    if (cs) {
        m.emit(Op::kMov, D(id), sh::isrc(fc, sh::swz_rep(0)));
    } else if (vs) {
        m.emit(Op::kMov, D(id), sh::isrc(fc, sh::swz_rep(0)));
        m.emit(Op::kUShr, D(id), R(id), sh::msrc(m.imm_u(0, 0, 0, 0)));
        m.emit(Op::kIMul, D(id), R(id), sh::msrc(m.imm_u(11, 11, 11, 11)));
        m.emit(Op::kAnd, D(id), R(id), sh::msrc(m.imm_u(15, 15, 15, 15)));
    } else {
        m.emit(Op::kF2I, D(a), I(fc));
        m.emit(Op::kIMul, D(id), R(a, sh::swz_rep(1)), sh::msrc(m.imm_u(8, 8, 8, 8)));
        m.emit(Op::kIAdd, D(id), R(id), R(a, sh::swz_rep(0)));
    }
    // coordinates of an id: 1D (id), 1D arrays and 2D (id & 7, id >> 3), else (id & 3, (id >> 2) & 1, id >> 3)
    auto coords = [&](uint32_t dst, uint32_t src) {
        const bool lin = tg == T::k1D, two = tg == T::k1DArray || tg == T::k2D;
        if (lin) { m.emit(Op::kMov, D(dst), R(src)); return; }
        m.emit(Op::kAnd, D(dst, 0x1), R(src), sh::msrc(m.imm_u(two ? 7 : 3, 0, 0, 0)));
        m.emit(Op::kUShr, D(dst, 0x2), R(src, sh::swz_rep(0)), sh::msrc(m.imm_u(0, two ? 3 : 2, 0, 0)));
        if (!two) {
            m.emit(Op::kAnd, D(dst, 0x2), R(dst), sh::msrc(m.imm_u(0, 1, 0, 0)));
            m.emit(Op::kUShr, D(dst, 0x4), R(src, sh::swz_rep(0)), sh::msrc(m.imm_u(0, 0, 3, 0)));
        }
    };
    m.emit(Op::kIAdd, D(c0), R(id), sh::msrc(m.imm_u(~0u, ~0u, ~0u, ~0u))); // lane 0 at -1
    coords(c0, c0);
    coords(c1, id);
    // big: 1D atomics at 3 id in tiles of 32 texels, every bit of the Morton spread
    if (big) m.emit(Op::kIMul, D(c2), R(id), sh::msrc(m.imm_u(3, 3, 3, 3)));
    else m.emit(Op::kUShr, D(c2), R(id), sh::msrc(m.imm_u(1, 1, 1, 1)));
    coords(c2, c2);
    sh::Inst& ld = m.emit(Op::kLdImg, D(v), R(c0));
    ld.unit = 0, ld.target = tg;
    sh::Inst& st = m.emit(Op::kStImg, sh::Dst{}, R(c1), R(v));
    st.unit = 1, st.target = tg;
    sh::Inst& at = m.emit(Op::kAtomImg, D(w, 0x1), R(c2), R(id), R(v));
    at.unit = 2, at.target = tg, at.atom = aop;
    m.emit(Op::kIAdd, D(v, 0x1), R(v), R(w));
    if (cs) {
        m.sbuf(0, true);
        m.emit(Op::kIMul, D(a, 0x1), R(id), sh::msrc(m.imm_u(16, 0, 0, 0)));
        sh::Dst none;
        m.emit(Op::kStG, none, R(a, sh::swz_rep(0)), R(v)).unit = 0;
    } else {
        m.emit(vs ? Op::kI2F : Op::kMov, O(o), R(v));
    }
    Env e;
    auto make = [&](uint32_t w, uint32_t h, uint32_t d, uint32_t comps, bool flt, uint32_t seed) {
        Env::Img im;
        im.w = w, im.h = h, im.d = d, im.comps = comps, im.flt = flt, im.slice = slice, im.slice_z = 3;
        im.ltw = 2, im.lth = 1;
        for (uint32_t i = 0; i < w * h * (slice ? 1 : d) * comps; ++i) im.texels.push_back(i * 0x9e3779b9u + seed);
        return im;
    };
    const bool lin = tg == T::k1D, two = tg == T::k1DArray || tg == T::k2D;
    const uint32_t layers = 2;
    const uint32_t w0 = lin ? 13 : two ? 6 : 3, h0 = lin || tg == T::k1DArray ? 1 : 2, d0 = lin || tg == T::k2D ? 1 : layers;
    e.img[0] = make(w0, h0, d0, 4, flt_atom, 1);
    e.img[1] = make(lin ? 14 : two ? 7 : 4, h0, d0, 1, false, 2);
    e.img[2] = make(lin ? 8 : two ? 4 : 2, h0, d0, 1, flt_atom, 3);
    if (tg == T::k1DArray) e.img[0].d = e.img[1].d = e.img[2].d = 2;
    if (big) e.img[2] = make(44, 1, 1, 1, false, 4), e.img[2].ltw = 5, e.img[2].lth = 4; // tiles w = h or 2h (layout.cc)
    Key k = vs ? Key{} : key_rts();
    for (uint32_t u = 0; slice && u < 3; ++u) k.img_slice |= 1u << u;
    Opts op;
    op.mutations = mutations;
    op.is_float = false;
    op.helpers = vs ? 0 : 0x0810u;
    if (cs) {
        e.sbuf[0].assign(64, 0);
        run_cs(name, m, e, mutations);
    } else if (vs) {
        run_vs(name, m, k, e, op);
    } else {
        run_fs(name, m, k, e, op);
    }
}

// Loads of an image after its own store and atomic see them: the image fences
void t_images_rw(int mutations) {
    using T = sh::TexTarget;
    sh::Module m;
    m.stage = sh::Stage::kFragment;
    const uint32_t fc = m.input(sh::Sem::kFragCoord, 0);
    const uint32_t o = m.output(sh::Sem::kColor, 0);
    const uint32_t a = m.temp(), v = m.temp(), w = m.temp(), x = m.temp();
    m.image(0, T::k2D, sh::TexRet::kUint, true);
    m.image(1, T::k2D, sh::TexRet::kUint, true);
    m.emit(Op::kF2I, D(a), I(fc));
    m.emit(Op::kIMul, D(v), R(a, sh::swz_rep(1)), sh::msrc(m.imm_u(8, 8, 8, 8)));
    m.emit(Op::kIAdd, D(v), R(v), R(a, sh::swz_rep(0)));
    sh::Inst& st = m.emit(Op::kStImg, sh::Dst{}, R(a), R(v));
    st.unit = 0, st.target = T::k2D;
    sh::Inst& ld = m.emit(Op::kLdImg, D(w), R(a));
    ld.unit = 0, ld.target = T::k2D;
    sh::Inst& at = m.emit(Op::kAtomImg, D(x, 0x1), R(a), R(v), R(v));
    at.unit = 1, at.target = T::k2D, at.atom = sh::AtomOp::kAdd;
    sh::Inst& l2 = m.emit(Op::kLdImg, D(x), R(a));
    l2.unit = 1, l2.target = T::k2D;
    m.emit(Op::kIAdd, D(w, 0x2), R(w, sh::swz_rep(0)), R(x, sh::swz_rep(0)));
    m.emit(Op::kMov, O(o), R(w));
    Env e;
    for (uint32_t u = 0; u < 2; ++u) {
        Env::Img im;
        im.w = 8, im.h = 2, im.d = 1, im.comps = 1, im.ltw = 2, im.lth = 1;
        for (uint32_t i = 0; i < 16; ++i) im.texels.push_back(i * 77u + u);
        e.img[static_cast<uint8_t>(u)] = im;
    }
    Opts op;
    op.mutations = mutations;
    op.is_float = false;
    run_fs("fs images read after write", m, key_rts(), e, op);
}

void t_images_all() {
    using T = sh::TexTarget;
    using A = sh::AtomOp;
    t_images(T::k2D, false, A::kAdd, false, false, 60, "fs images 2d");
    t_images(T::k1D, false, A::kUMax, false, false, 20, "fs images 1d");
    t_images(T::k1DArray, false, A::kIMin, false, false, 20, "fs images 1d array");
    t_images(T::k3D, false, A::kCmpXchg, false, false, 40, "fs images 3d");
    t_images(T::k2DArray, false, A::kXor, false, false, 20, "fs images 2d array");
    t_images(T::k2DArray, false, A::kOr, false, false, 0, "fs images 2d array or");
    t_images(T::k1D, false, A::kAnd, false, false, 0, "fs images 1d and");
    t_images(T::k1DArray, false, A::kIMax, false, false, 0, "fs images 1d array imax");
    t_images(T::k2D, true, A::kAdd, false, false, 20, "fs images 3d slice");
    t_images(T::k2D, false, A::kXchg, true, false, 20, "fs images float exchange");
    t_images(T::k2D, false, A::kAdd, true, false, 0, "fs images float add refused");
    t_images(T::k2DArray, false, A::kUMin, false, true, 40, "vs images 2d array");
    t_images(T::k1D, false, A::kAdd, false, false, 60, "fs images 1d wide tiles", true);
    t_images_rw(60);
    t_images(T::k2DArray, false, A::kCmpXchg, false, 2, 40, "cs images 2d array");
    t_images(T::k2D, true, A::kXor, false, 2, 20, "cs images 3d slice");
}

// Device atomics of every op on one storage buffer, some lanes on one word, some out of range
void t_fs_atomics() {
    const sh::AtomOp ops[] = {sh::AtomOp::kAdd, sh::AtomOp::kIMin, sh::AtomOp::kIMax, sh::AtomOp::kUMin, sh::AtomOp::kUMax,
                              sh::AtomOp::kAnd, sh::AtomOp::kOr, sh::AtomOp::kXor, sh::AtomOp::kXchg, sh::AtomOp::kCmpXchg};
    for (uint32_t k = 0; k < 10; ++k) {
        sh::Module m = fs_module();
        const uint32_t a = m.input(sh::Sem::kGeneric, 0);
        const uint32_t o = m.output(sh::Sem::kColor, 0);
        const uint32_t t = m.temp(), v = m.temp(), w = m.temp(), q = m.temp();
        m.sbuf(4, true);
        // bytes 0 .. 30 for the first atomic, 32 .. 94 for the second (the IR runs lane groups one after the other):
        // misaligned lanes, words past the end of the 16; op 4 all past the end
        m.emit(Op::kMul, D(t), sh::abs(I(a)), sh::msrc(m.imm_f(3.0f, 1000.0f, 7.0f, 1.0f)));
        m.emit(Op::kF2I, D(t), R(t));
        m.emit(Op::kAnd, D(t, 0x1), R(t), sh::msrc(m.imm_u(0x1e, 0, 0, 0)));
        m.emit(Op::kIAdd, D(t, 0x1), R(t), sh::msrc(m.imm_u(k & 1 ? 4 : 0, 0, 0, 0)));
        m.emit(Op::kIAdd, D(t, 0x4), R(t, sh::swz_rep(1)), sh::msrc(m.imm_u(0, 0, 0xfffffff0u, 0)));
        m.emit(Op::kIAdd, D(t, 0x1), R(t), sh::msrc(m.imm_u(k == 4 ? 64 : 0, 0, 0, 0)));
        sh::Inst& at = m.emit(Op::kAtomG, D(v), R(t, sh::swz_rep(0)), R(t, sh::swz_rep(2)), R(t, sh::swz_rep(3)));
        at.unit = 4, at.atom = ops[k];
        m.emit(Op::kIMul, D(q, 0x1), R(t, sh::swz_rep(0)), sh::msrc(m.imm_u(2, 0, 0, 0)));
        m.emit(Op::kAnd, D(q, 0x2), R(t, sh::swz_rep(0)), sh::msrc(m.imm_u(0, 2, 0, 0)));
        m.emit(Op::kIAdd, D(q, 0x1), R(q), R(q, sh::swz_rep(1)));
        m.emit(Op::kIAdd, D(t, 0x8), R(q, sh::swz_rep(0)), sh::msrc(m.imm_u(0, 0, 0, 32)));
        sh::Inst& at2 = m.emit(Op::kAtomG, D(w, 0x1), R(t, sh::swz_rep(3)), R(t, sh::swz_rep(1)), R(v));
        at2.unit = 4, at2.atom = ops[k];
        m.emit(Op::kIAdd, D(v, 0x1), R(v), R(w));
        m.emit(Op::kMov, O(o), R(v));
        Env e;
        for (uint32_t i = 0; i < 16; ++i) e.sbuf[4].push_back(i * 0x9e3779b9u ^ 0xfffffff0u * (i & 1));
        Opts op;
        op.mutations = k == 9 ? 60 : k == 0 ? 40 : 0;
        op.helpers = k & 1 ? 0x8421u : 0;
        char name[48];
        std::snprintf(name, sizeof(name), "fs atomic %u", k);
        run_fs(name, m, key_rts(), e, op);
    }
}

// Vertex shader storage: per-vertex stores, loads past the end read 0, an unbound buffer reads 0 and drops stores
void t_vs_storage() {
    sh::Module m;
    m.stage = sh::Stage::kVertex;
    const uint32_t vid = m.input(sh::Sem::kVertexId, 0);
    const uint32_t p = m.output(sh::Sem::kPosition, 0);
    const uint32_t a = m.temp(), v = m.temp(), w = m.temp();
    m.sbuf(0, false);
    m.sbuf(3, true);
    m.sbuf(5, true);
    m.emit(Op::kIMul, D(a), sh::isrc(vid, sh::swz_rep(0)), sh::msrc(m.imm_u(4, 8, 12, 0)));
    sh::Inst& ld = m.emit(Op::kLdG, D(v), R(a, sh::swz_rep(1)));
    ld.unit = 0;
    sh::Inst& ld2 = m.emit(Op::kLdG, D(w, 0x1), R(a, sh::swz_rep(0)));
    ld2.unit = 5;
    m.emit(Op::kIAdd, D(v, 0x1), R(v), R(w));
    sh::Dst none;
    sh::Inst& st = m.emit(Op::kStG, none, R(a, sh::swz_rep(2)), R(v));
    st.unit = 3;
    sh::Inst& st2 = m.emit(Op::kStG, none, R(a, sh::swz_rep(0)), R(v));
    st2.unit = 5;
    m.emit(Op::kI2F, O(p), R(v));
    Key k;
    Env e;
    for (uint32_t i = 0; i < 40; ++i) e.sbuf[0].push_back(i * 0x01010101u + 7);
    e.sbuf[3].assign(150, 0x5a5a5a5au);
    Opts op;
    op.mutations = 60;
    run_vs("vs storage buffers", m, k, e, op);
}

// Compute: every id input stored per invocation, an out-of-range store, partial SIMD groups
void t_cs_ids(uint32_t lx, uint32_t ly, uint32_t lz, uint32_t gx, uint32_t gy, int mutations, const char* name) {
    sh::Module m;
    m.stage = sh::Stage::kCompute;
    m.local_size[0] = lx, m.local_size[1] = ly, m.local_size[2] = lz;
    const uint32_t li = m.input(sh::Sem::kLocalId, 0), gi = m.input(sh::Sem::kGroupId, 0), ng = m.input(sh::Sem::kNumGroups, 0);
    const uint32_t gl = m.input(sh::Sem::kGlobalId, 0), ix = m.input(sh::Sem::kLocalIndex, 0);
    const uint32_t a = m.temp(), v = m.temp(), w = m.temp();
    m.sbuf(1, true);
    // linear global index (z * h + y) * w + x of the dispatch, 16 bytes each
    m.emit(Op::kIMul, D(a, 0x1), sh::isrc(ng, sh::swz_rep(0)), sh::msrc(m.imm_u(lx, 0, 0, 0)));
    m.emit(Op::kIMul, D(a, 0x2), sh::isrc(ng, sh::swz_rep(1)), sh::msrc(m.imm_u(0, ly, 0, 0)));
    m.emit(Op::kIMul, D(w, 0x1), sh::isrc(gl, sh::swz_rep(2)), R(a, sh::swz_rep(1)));
    m.emit(Op::kIAdd, D(w, 0x1), R(w), sh::isrc(gl, sh::swz_rep(1)));
    m.emit(Op::kIMul, D(w, 0x1), R(w), R(a, sh::swz_rep(0)));
    m.emit(Op::kIAdd, D(w, 0x1), R(w), sh::isrc(gl, sh::swz_rep(0)));
    m.emit(Op::kIMul, D(w, 0x1), R(w), sh::msrc(m.imm_u(16, 0, 0, 0)));
    // x: local id packed, y: group id packed, z: local index, w: group counts packed
    m.emit(Op::kIMul, D(v, 0x1), sh::isrc(li, sh::swz_rep(2)), sh::msrc(m.imm_u(256, 0, 0, 0)));
    m.emit(Op::kIAdd, D(v, 0x1), R(v), sh::isrc(li, sh::swz_rep(1)));
    m.emit(Op::kIMul, D(v, 0x1), R(v), sh::msrc(m.imm_u(256, 0, 0, 0)));
    m.emit(Op::kIAdd, D(v, 0x1), R(v), sh::isrc(li, sh::swz_rep(0)));
    m.emit(Op::kIMul, D(v, 0x2), sh::isrc(gi, sh::swz_rep(2)), sh::msrc(m.imm_u(0, 256, 0, 0)));
    m.emit(Op::kIAdd, D(v, 0x2), R(v), sh::isrc(gi, sh::swz_rep(1)));
    m.emit(Op::kIMul, D(v, 0x2), R(v), sh::msrc(m.imm_u(0, 256, 0, 0)));
    m.emit(Op::kIAdd, D(v, 0x2), R(v), sh::isrc(gi, sh::swz_rep(0)));
    m.emit(Op::kMov, D(v, 0x4), sh::isrc(ix, sh::swz_rep(0)));
    m.emit(Op::kIMul, D(v, 0x8), sh::isrc(ng, sh::swz_rep(2)), sh::msrc(m.imm_u(0, 0, 0, 256)));
    m.emit(Op::kIAdd, D(v, 0x8), R(v), sh::isrc(ng, sh::swz_rep(1)));
    m.emit(Op::kIMul, D(v, 0x8), R(v), sh::msrc(m.imm_u(0, 0, 0, 256)));
    m.emit(Op::kIAdd, D(v, 0x8), R(v), sh::isrc(ng, sh::swz_rep(0)));
    sh::Dst none;
    sh::Inst& st = m.emit(Op::kStG, none, R(w, sh::swz_rep(0)), R(v));
    st.unit = 1;
    Env e;
    e.groups[0] = gx, e.groups[1] = gy, e.groups[2] = 1;
    // the buffer ends three words into the last invocation's vector
    e.sbuf[1].assign(lx * ly * lz * gx * gy * 4 - 3, 0x5a5a5a5au);
    run_cs(name, m, e, mutations);
}

// Shared memory across SIMD groups: stores, a barrier, loads of other invocations' words; atomics of every op on
// the invocation's own word with their old values, a shared counter, accesses outside the shared bytes
void t_cs_shared(sh::AtomOp aop, int mutations, const char* name) {
    sh::Module m;
    m.stage = sh::Stage::kCompute;
    m.local_size[0] = 13, m.local_size[1] = 5, m.local_size[2] = 1; // 65 threads: 3 SIMD groups, the last of 1
    const uint32_t n = 65;
    m.shared_bytes = (2 * n + 1) * 4;
    const uint32_t ix = m.input(sh::Sem::kLocalIndex, 0), gl = m.input(sh::Sem::kGlobalId, 0), gi = m.input(sh::Sem::kGroupId, 0);
    const uint32_t a = m.temp(), v = m.temp(), w = m.temp(), o = m.temp(), z = m.temp();
    m.sbuf(0, true);
    sh::Dst none, one;
    one.mask = 0x1;
    // a.x own word, a.y word of index + 33 mod n, a.z own atomic word, a.w the counter
    m.emit(Op::kIMul, D(a, 0x1), sh::isrc(ix, sh::swz_rep(0)), sh::msrc(m.imm_u(4, 0, 0, 0)));
    m.emit(Op::kIAdd, D(a, 0x2), sh::isrc(ix, sh::swz_rep(0)), sh::msrc(m.imm_u(0, 33, 0, 0)));
    m.emit(Op::kUMod, D(a, 0x2), R(a), sh::msrc(m.imm_u(0, n, 0, 0)));
    m.emit(Op::kIMul, D(a, 0x2), R(a), sh::msrc(m.imm_u(0, 4, 0, 0)));
    m.emit(Op::kIAdd, D(a, 0x4), R(a, sh::swz_rep(0)), sh::msrc(m.imm_u(0, 0, 4 * n, 0)));
    m.emit(Op::kMov, D(a, 0x8), sh::msrc(m.imm_u(0, 0, 0, 8 * n)));
    // own word and atomic word: index * 0x10001 + 3
    m.emit(Op::kIMul, D(v, 0x1), sh::isrc(ix, sh::swz_rep(0)), sh::msrc(m.imm_u(0x10001, 0, 0, 0)));
    m.emit(Op::kIAdd, D(v, 0x1), R(v), sh::msrc(m.imm_u(3, 0, 0, 0)));
    sh::Inst& s0 = m.emit(Op::kStS, one, R(a, sh::swz_rep(0)), R(v, sh::swz_rep(0)));
    (void)s0;
    sh::Inst& s1 = m.emit(Op::kStS, one, R(a, sh::swz_rep(2)), R(v, sh::swz_rep(0)));
    (void)s1;
    // the counter starts at 0 by invocation 0
    m.emit(Op::kIEq, D(z, 0x1), sh::isrc(ix, sh::swz_rep(0)), sh::msrc(m.imm_u(0, 0, 0, 0)));
    m.emit(Op::kIf, {}, R(z, sh::swz_rep(0)));
    sh::Inst& s2 = m.emit(Op::kStS, one, R(a, sh::swz_rep(3)), sh::msrc(m.imm_u(0, 0, 0, 0)));
    (void)s2;
    m.emit(Op::kEndIf);
    m.emit(Op::kBarrier, sh::Dst{});
    sh::Inst& l0 = m.emit(Op::kLdS, D(w, 0x1), R(a, sh::swz_rep(1)));
    (void)l0;
    m.emit(Op::kIMul, D(o, 0x1), sh::isrc(gl, sh::swz_rep(0)), sh::msrc(m.imm_u(0x01000193, 0, 0, 0)));
    sh::Inst& at = m.emit(Op::kAtomS, D(w, 0x2), R(a, sh::swz_rep(2)), R(o, sh::swz_rep(0)), R(v, sh::swz_rep(0)));
    at.atom = aop;
    sh::Inst& cnt = m.emit(Op::kAtomS, D(z, 0x1), R(a, sh::swz_rep(3)), sh::msrc(m.imm_u(1, 1, 1, 1)), sh::msrc(m.imm_u(0, 0, 0, 0)));
    cnt.atom = sh::AtomOp::kAdd;
    // outside: just past the shared bytes and misaligned reads give 0, stores there are dropped
    sh::Inst& lo = m.emit(Op::kLdS, D(w, 0xc), sh::msrc(m.imm_u(m.shared_bytes - 4, 0, 0, 0)));
    (void)lo;
    sh::Inst& so = m.emit(Op::kStS, one, sh::msrc(m.imm_u(m.shared_bytes, 0, 0, 0)), R(v, sh::swz_rep(0)));
    (void)so;
    m.emit(Op::kIAdd, D(z, 0x2), sh::isrc(ix, sh::swz_rep(0)), sh::msrc(m.imm_u(0, 2, 0, 0)));
    sh::Inst& lm2 = m.emit(Op::kLdS, D(o, 0x2), R(z, sh::swz_rep(1)));
    (void)lm2;
    m.emit(Op::kIAdd, D(w, 0x8), R(w), R(o, sh::swz_rep(1)));
    m.emit(Op::kBarrier, sh::Dst{});
    // after the second barrier the counter is n
    sh::Inst& lc = m.emit(Op::kLdS, D(o, 0x1), R(a, sh::swz_rep(3)));
    (void)lc;
    m.emit(Op::kIAdd, D(w, 0x1), R(w), R(o, sh::swz_rep(0)));
    m.emit(Op::kIMul, D(o, 0x1), sh::isrc(gi, sh::swz_rep(0)), sh::msrc(m.imm_u(n, 0, 0, 0)));
    m.emit(Op::kIAdd, D(o, 0x1), R(o), sh::isrc(ix, sh::swz_rep(0)));
    m.emit(Op::kIMul, D(o, 0x1), R(o), sh::msrc(m.imm_u(16, 0, 0, 0)));
    sh::Inst& st = m.emit(Op::kStG, none, R(o, sh::swz_rep(0)), R(w));
    st.unit = 0;
    Env e;
    e.groups[0] = 2;
    e.sbuf[0].assign(2 * n * 4, 0x77777777u);
    run_cs(name, m, e, mutations);
}

void t_cs_all() {
    t_cs_ids(8, 4, 2, 3, 2, 60, "cs ids 8x4x2");
    t_cs_ids(5, 3, 3, 2, 1, 30, "cs ids 5x3x3 partial simd group");
    t_cs_ids(1, 1, 1, 4, 3, 20, "cs ids single invocation");
    using A = sh::AtomOp;
    const A ops[] = {A::kAdd, A::kUMin, A::kIMin, A::kUMax, A::kIMax, A::kAnd, A::kOr, A::kXor, A::kXchg, A::kCmpXchg};
    const char* names[] = {"cs shared add", "cs shared umin", "cs shared imin", "cs shared umax", "cs shared imax",
                           "cs shared and", "cs shared or", "cs shared xor", "cs shared xchg", "cs shared cmpxchg"};
    for (uint32_t k = 0; k < 10; ++k) t_cs_shared(ops[k], k ? 15 : 80, names[k]);
}

// Stores of immediates after 0-47 filler ops: a store's data move lands on every LIR capacity boundary
void t_lir_growth() {
    for (uint32_t n = 0; n < 48; ++n) {
        sh::Module m;
        m.stage = sh::Stage::kCompute;
        m.local_size[0] = 4, m.local_size[1] = 1, m.local_size[2] = 1;
        m.shared_bytes = 64;
        const uint32_t ix = m.input(sh::Sem::kLocalIndex, 0), a = m.temp(), v = m.temp();
        m.sbuf(0, true);
        sh::Dst none, one;
        one.mask = 0x1;
        m.emit(Op::kIMul, D(a, 0x1), sh::isrc(ix, sh::swz_rep(0)), sh::msrc(m.imm_u(16, 0, 0, 0)));
        m.emit(Op::kMov, D(v), sh::msrc(m.imm_u(1, 2, 3, 4)));
        for (uint32_t k = 0; k < n; ++k)
            m.emit(k & 1 ? Op::kIAdd : Op::kXor, D(v, 1u << (k & 3)), R(v), sh::isrc(ix, sh::swz_rep(0)));
        m.emit(Op::kStS, one, R(a, sh::swz_rep(0)), sh::msrc(m.imm_u(0x1234567u + n, 0, 0, 0)));
        m.emit(Op::kStG, none, R(a, sh::swz_rep(0)), sh::msrc(m.imm_u(0xabc00 + n, 0x5000 + n, 0x7000, 0x9000 + n))).unit = 0;
        m.emit(Op::kLdS, D(v, 0x1), R(a, sh::swz_rep(0)));
        m.emit(Op::kIAdd, D(a, 0x1), R(a), sh::msrc(m.imm_u(64, 0, 0, 0)));
        m.emit(Op::kStG, none, R(a, sh::swz_rep(0)), R(v)).unit = 0;
        Env e;
        e.groups[0] = 1;
        e.sbuf[0].assign(32, 0x77777777u);
        char name[48];
        std::snprintf(name, sizeof name, "lir growth %u", n);
        run_cs(name, m, e, 0);
    }
}

// ---- random programs: typed temps (0-3 float, 4-7 int), control flow, relative access

struct RandGen {
    std::mt19937 rng;
    sh::Module& m;
    uint32_t ft = 0, it = 0, arr = 0, in0 = 0, in1 = 0;
    int depth = 0, loops = 0;
    explicit RandGen(uint32_t seed, sh::Module& mod) : rng(seed), m(mod) {}
    uint32_t r(uint32_t n) { return rng() % n; }
    uint8_t sw() { return sh::swz(static_cast<uint8_t>(r(4)), static_cast<uint8_t>(r(4)), static_cast<uint8_t>(r(4)), static_cast<uint8_t>(r(4))); }
    uint8_t mask() { return static_cast<uint8_t>(1 + r(15)); }
    sh::Src fsrc(bool mods = true) {
        sh::Src s;
        switch (r(8)) {
        case 0: s = I(in0, sw()); break;
        case 1: s = I(in1, sw()); break;
        case 2: s = sh::msrc(m.imm_f(float(int(r(17)) - 8) * 0.25f, 1.5f, -3.0f, float(r(100)) * 0.37f), sw()); break;
        case 3: s = sh::csrc(0, r(4), sw()); break;
        case 4: {
            s = R(arr, sw());
            s.rel = it + r(4), s.rel_comp = static_cast<uint8_t>(r(4));
            break;
        }
        default: s = R(ft + r(4), sw()); break;
        }
        if (mods && r(4) == 0) s.neg = true;
        if (mods && r(6) == 0) s.abs = true;
        return s;
    }
    sh::Src isrc() {
        switch (r(6)) {
        case 0: return sh::msrc(m.imm_u(r(300), rng(), 0xffffffffu, r(40)), sw());
        case 1: return sh::csrc(1, r(4), sw());
        default: return R(it + r(4), sw());
        }
    }
    sh::Dst fdst() { return D(ft + r(4), mask()); }
    sh::Dst idst() { return D(it + r(4), mask()); }
    void op() {
        static const Op fops[] = {Op::kAdd, Op::kMul, Op::kMin, Op::kMax, Op::kFloor, Op::kCeil, Op::kTrunc, Op::kFract,
                                  Op::kSign, Op::kMov, Op::kRound};
        static const Op iops[] = {Op::kIAdd, Op::kISub, Op::kIMul, Op::kINeg, Op::kIAbs, Op::kIMin, Op::kIMax, Op::kUMin,
                                  Op::kUMax, Op::kShl, Op::kIShr, Op::kUShr, Op::kAnd, Op::kOr, Op::kXor, Op::kNot,
                                  Op::kIDiv, Op::kUDiv, Op::kIMod, Op::kUMod, Op::kMov};
        static const Op cmps[] = {Op::kSlt, Op::kSle, Op::kSeq, Op::kSne, Op::kSge, Op::kSgt};
        static const Op icmps[] = {Op::kILt, Op::kIGe, Op::kIEq, Op::kINe, Op::kULt, Op::kUGe};
        switch (r(10)) {
        case 0: case 1: case 2: {
            const Op o = fops[r(sizeof(fops) / sizeof(fops[0]))];
            sh::Inst& in = m.emit(o, fdst(), fsrc(), fsrc());
            if (sh::op_info(o).srcs < 2) in.src[1] = {};
            if (o != Op::kMov && r(5) == 0) in.dst.sat = true;
            break;
        }
        case 3: case 4: {
            const Op o = iops[r(sizeof(iops) / sizeof(iops[0]))];
            sh::Inst& in = m.emit(o, idst(), isrc(), isrc());
            if (sh::op_info(o).srcs < 2) in.src[1] = {};
            break;
        }
        case 5: m.emit(cmps[r(6)], idst(), fsrc(), fsrc()); break;
        case 6: m.emit(icmps[r(6)], idst(), isrc(), isrc()); break;
        case 7: {
            const uint32_t k = r(4);
            if (k == 0) m.emit(Op::kI2F, fdst(), isrc());
            else if (k == 1) m.emit(Op::kU2F, fdst(), isrc());
            else if (k == 2) m.emit(Op::kF2I, idst(), fsrc(false));
            else m.emit(Op::kF2U, idst(), fsrc(false));
            break;
        }
        case 8:
            if (r(2)) m.emit(Op::kSel, fdst(), isrc(), fsrc(false), fsrc(false));
            else m.emit(Op::kSel, idst(), isrc(), isrc(), isrc());
            break;
        default: {
            // relative write into the array, index from an int temp masked to [0, 7]
            m.emit(Op::kAnd, D(it + 3, 0x1), isrc(), sh::msrc(m.imm_u(7, 7, 7, 7)));
            sh::Dst d = D(arr + r(4), mask());
            d.rel = it + 3, d.rel_comp = 0;
            m.emit(Op::kMov, d, fsrc());
            break;
        }
        }
    }
    void block(int n) {
        for (int k = 0; k < n; ++k) {
            const uint32_t c = r(14);
            if (c == 0 && depth < 3) {
                ++depth;
                m.emit(Op::kIf, {}, isrc());
                block(1 + static_cast<int>(r(4)));
                if (r(2)) {
                    m.emit(Op::kElse);
                    block(1 + static_cast<int>(r(3)));
                }
                m.emit(Op::kEndIf);
                --depth;
            } else if (c == 1 && depth < 3 && loops < 2) {
                // counted loop: the counter is not touched by the body
                ++depth, ++loops;
                const uint32_t cnt = m.temp(), cond = m.temp();
                m.emit(Op::kMov, D(cnt, 0x1), sh::msrc(m.imm_u(0, 0, 0, 0)));
                m.emit(Op::kLoop);
                m.emit(Op::kIAdd, D(cnt, 0x1), R(cnt), sh::msrc(m.imm_u(1, 1, 1, 1)));
                m.emit(Op::kULt, D(cond, 0x1), sh::msrc(m.imm_u(1 + r(4), 0, 0, 0), sh::swz_rep(0)), R(cnt, sh::swz_rep(0)));
                m.emit(Op::kIf, {}, X(cond));
                m.emit(Op::kBreak);
                m.emit(Op::kEndIf);
                block(1 + static_cast<int>(r(4)));
                if (r(2)) {
                    m.emit(Op::kIf, {}, isrc());
                    m.emit(r(2) ? Op::kBreak : Op::kCont);
                    m.emit(Op::kEndIf);
                    block(1 + static_cast<int>(r(2)));
                }
                m.emit(Op::kEndLoop);
                --depth, --loops;
            } else if (c == 2 && depth > 0 && m.stage == sh::Stage::kFragment) {
                m.emit(r(3) ? Op::kKill : Op::kRet, {}, isrc());
                if (m.code.back().op == Op::kRet) m.code.back().src[0] = {};
            } else {
                op();
            }
        }
    }
};

void print_module(const sh::Module& m) {
    static const char* files = "-rioci";
    auto src = [&](const sh::Src& s) {
        if (s.file == sh::File::kNone) return std::string("_");
        std::string r = (s.neg ? "-" : "") + std::string(s.abs ? "|" : "") + files[static_cast<int>(s.file)] + std::to_string(s.index);
        if (s.file == sh::File::kConst) r += "[" + std::to_string(s.buf) + "]";
        if (s.rel != sh::kNoRel) r += "[r" + std::to_string(s.rel) + "." + "xyzw"[s.rel_comp] + "]";
        r += ".";
        for (int c = 0; c < 4; ++c) r += "xyzw"[sh::swz_comp(s.swizzle, static_cast<uint8_t>(c))];
        return r;
    };
    for (const sh::Inst& in : m.code) {
        std::string d;
        if (in.dst.file != sh::File::kNone) {
            d = files[static_cast<int>(in.dst.file)] + std::to_string(in.dst.index);
            if (in.dst.rel != sh::kNoRel) d += "[r" + std::to_string(in.dst.rel) + "." + "xyzw"[in.dst.rel_comp] + "]";
            d += ".";
            for (int c = 0; c < 4; ++c)
                if (in.dst.mask >> c & 1) d += "xyzw"[c];
            if (in.dst.sat) d += "_sat";
        }
        std::printf("  %s %s", sh::op_info(in.op).name, d.c_str());
        for (uint32_t k = 0; k < sh::op_info(in.op).srcs; ++k) std::printf(" %s", src(in.src[k]).c_str());
        std::printf("\n");
    }
}

int only_seed = 0;

void t_random(int count) {
    int ran = 0;
    for (int seed = only_seed ? only_seed : 1; seed <= (only_seed ? only_seed : count); ++seed) {
        const bool vs = seed % 4 == 0;
        sh::Module m;
        m.stage = vs ? sh::Stage::kVertex : sh::Stage::kFragment;
        RandGen g(static_cast<uint32_t>(seed) * 2654435761u, m);
        if (vs) {
            g.in0 = m.input(sh::Sem::kGeneric, 0);
            g.in1 = m.input(sh::Sem::kGeneric, 1);
        } else {
            g.in0 = m.input(sh::Sem::kGeneric, 0);
            g.in1 = m.input(sh::Sem::kGeneric, 1, sh::Interp::kFlat);
        }
        m.cbuf(0, 4);
        m.cbuf(1, 4);
        g.ft = m.temp(4), g.it = m.temp(4), g.arr = m.temp(4);
        m.array(g.arr, 4);
        for (uint32_t i = 0; i < 4; ++i) m.emit(Op::kMul, D(g.ft + i), I(g.in0, g.sw()), sh::msrc(m.imm_f(1.0f + i, -0.5f, 2.0f, 0.25f)));
        for (uint32_t i = 0; i < 4; ++i) m.emit(Op::kF2I, D(g.it + i), sh::msrc(m.imm_f(float(i), 7.0f, -3.0f, 100.0f)));
        for (uint32_t i = 0; i < 4; ++i) m.emit(Op::kMov, D(g.arr + i), I(g.in1, g.sw()));
        g.block(8 + static_cast<int>(g.r(16)));
        Key k = key_rts(2);
        Env e;
        e.cbuf[0] = {u(0.5f), u(-1.25f), u(3.0f), u(0.125f), u(2.0f), u(-0.0f), u(7.5f), u(-2.0f),
                     u(1.0f), u(10.0f), u(-0.75f), u(4.0f), u(0.0f), u(1.5f), u(-6.0f), u(0.3f)};
        e.cbuf[1] = {3, 0xffffffffu, 0x80000000u, 17, 255, 256, 0x7fffffffu, 2, 31, 32, 1, 0, 0xfffffff0u, 5, 1000, 65536};
        std::string name = std::string(vs ? "random vs " : "random fs ") + std::to_string(seed);
        // the array reaches the outputs too: its bits fold into the int temps
        for (uint32_t i = 0; i < 4; ++i) m.emit(Op::kXor, D(g.it + i), R(g.it + i), R(g.arr + i, g.sw()));
        if (only_seed) print_module(m);
        if (vs) {
            // every temp reaches an output, so that the mutation check sees few dead instructions
            m.emit(Op::kMov, O(m.output(sh::Sem::kPosition, 0)), R(g.ft));
            for (uint32_t i = 1; i < 4; ++i) m.emit(Op::kMov, O(m.output(sh::Sem::kGeneric, static_cast<uint8_t>(i))), R(g.ft + i));
            for (uint32_t i = 0; i < 4; ++i) m.emit(Op::kMov, O(m.output(sh::Sem::kGeneric, static_cast<uint8_t>(4 + i))), R(g.it + i));
            Key kv;
            for (uint32_t a = 0; a < 2; ++a) kv.attribs[a].used = true, kv.attribs[a].stride = 16 + 4 * a;
            Opts op;
            op.tol = 0;
            op.mutations = seed % 3 == 0 ? 25 : 0;
            run_vs(name.c_str(), m, kv, e, op);
        } else {
            for (uint32_t i = 0; i < 8; ++i) m.emit(Op::kMov, O(m.output(sh::Sem::kColor, static_cast<uint8_t>(i))), R(i < 4 ? g.ft + i : g.it + i - 4));
            k = key_rts(8);
            Opts op;
            op.tol = 0;
            op.mutations = seed % 3 == 0 ? 25 : 0;
            run_fs(name.c_str(), m, k, e, op);
        }
        ++ran;
    }
    if (verbose) std::printf("  %d random programs\n", ran);
}

// ---- vertex shader tests

void t_vs_basic() {
    sh::Module m;
    m.stage = sh::Stage::kVertex;
    const uint32_t a0 = m.input(sh::Sem::kGeneric, 0), a1 = m.input(sh::Sem::kGeneric, 1), a3 = m.input(sh::Sem::kGeneric, 3);
    const uint32_t vid = m.input(sh::Sem::kVertexId, 0), iid = m.input(sh::Sem::kInstanceId, 0);
    const uint32_t p = m.output(sh::Sem::kPosition, 0), v0 = m.output(sh::Sem::kGeneric, 0), v1 = m.output(sh::Sem::kTexCoord, 2);
    const uint32_t ps = m.output(sh::Sem::kPointSize, 0, 0x1);
    m.cbuf(0, 4);
    const uint32_t t = m.temp();
    m.emit(Op::kDp4, D(t, 0x1), I(a0), sh::csrc(0, 0));
    m.emit(Op::kDp4, D(t, 0x2), I(a0), sh::csrc(0, 1));
    m.emit(Op::kDp4, D(t, 0x4), I(a0), sh::csrc(0, 2));
    m.emit(Op::kDp4, D(t, 0x8), I(a0), sh::csrc(0, 3));
    m.emit(Op::kMov, O(p), R(t));
    m.emit(Op::kAdd, O(v0), I(a1), I(a3));
    m.emit(Op::kI2F, O(v1, 0x1), sh::isrc(vid, sh::swz_rep(0)));
    m.emit(Op::kI2F, O(v1, 0x2), sh::isrc(iid, sh::swz_rep(0)));
    m.emit(Op::kMov, O(v1, 0xc), I(a3));
    m.emit(Op::kMov, O(ps), sh::msrc(m.imm_f(4, 4, 4, 4)));
    Key k;
    k.attribs[0].used = true, k.attribs[0].stride = 16;
    k.attribs[1].used = true, k.attribs[1].stride = 12, k.attribs[1].comps = 3;
    k.attribs[3].used = true, k.attribs[3].stride = 8, k.attribs[3].comps = 2, k.attribs[3].divisor = 2;
    Env e;
    for (int i = 0; i < 16; ++i) e.cbuf[0].push_back(u(i % 5 == 0 ? 1.0f : 0.125f * float(i)));
    Opts op;
    op.tol = 1e-6f;
    run_vs("vs basic", m, k, e, op, nullptr, nullptr, 4);
    // link order given by the fragment shader
    Key kl;
    for (uint32_t i = 0; i < kMaxAttribs; ++i) kl.attribs[i] = k.attribs[i];
    sh::Io l0, l1;
    l0.sem = sh::Sem::kTexCoord, l0.index = 2, l1.sem = sh::Sem::kGeneric;
    kl.link.push(l0), kl.link.push(l1);
    run_vs("vs linked", m, kl, e, op, nullptr, nullptr, 4);
    Key kz;
    for (uint32_t i = 0; i < kMaxAttribs; ++i) kz.attribs[i] = k.attribs[i];
    kz.clip_z_minus_one = true;
    run_vs("vs clip z", m, kz, e, op, nullptr, nullptr, 4);
}

void t_vs_formats() {
    // unorm8, sign-extended 16-bit integers, half floats
    sh::Module m;
    m.stage = sh::Stage::kVertex;
    const uint32_t a0 = m.input(sh::Sem::kGeneric, 0), a1 = m.input(sh::Sem::kGeneric, 1), a2 = m.input(sh::Sem::kGeneric, 2);
    const uint32_t a4 = m.input(sh::Sem::kGeneric, 4);
    const uint32_t p = m.output(sh::Sem::kPosition, 0), v0 = m.output(sh::Sem::kGeneric, 0), v1 = m.output(sh::Sem::kGeneric, 1);
    const uint32_t v2 = m.output(sh::Sem::kGeneric, 2);
    m.emit(Op::kMov, O(p), I(a0));
    m.emit(Op::kMov, O(v0), I(a1));
    m.emit(Op::kMov, O(v1), I(a2));
    m.emit(Op::kMov, O(v2), I(a4));
    Key k;
    k.attribs[0].used = true, k.attribs[0].fmt = isa::MemFmt::kU8Norm, k.attribs[0].comps = 4, k.attribs[0].stride = 4;
    k.attribs[1].used = true, k.attribs[1].fmt = isa::MemFmt::kI16, k.attribs[1].comps = 3, k.attribs[1].stride = 8;
    k.attribs[1].conv = AttribConv::kSext;
    k.attribs[2].used = true, k.attribs[2].fmt = isa::MemFmt::kF16, k.attribs[2].comps = 2, k.attribs[2].stride = 4;
    k.attribs[4].used = true, k.attribs[4].fmt = isa::MemFmt::kI8, k.attribs[4].comps = 2, k.attribs[4].stride = 2;
    k.attribs[4].conv = AttribConv::kI2F;
    auto byte_at = [](uint32_t a, uint32_t e, uint32_t i) { return static_cast<uint8_t>((a * 37 + e * 11 + i * 101 + 5) & 0xff); };
    auto bytes = [&](uint32_t a, uint32_t stride) {
        std::vector<uint8_t> b(stride * 64);
        for (uint32_t e = 0; e < 64; ++e)
            for (uint32_t i = 0; i < stride; ++i) b[e * stride + i] = byte_at(a, e, i);
        if (a == 2)
            for (uint32_t e = 0; e < 64; ++e)
                for (uint32_t c = 0; c < 2; ++c) {
                    const uint16_t h = agxsim::float_to_half(0.375f * float(e) - 2.0f * float(c));
                    b[e * 4 + 2 * c] = static_cast<uint8_t>(h), b[e * 4 + 2 * c + 1] = static_cast<uint8_t>(h >> 8);
                }
        return b;
    };
    auto expect = [&](uint32_t a, uint32_t e, uint32_t c) -> uint32_t {
        if (a == 0) return u(static_cast<float>(byte_at(a, e, c)) / 255.0f);
        if (a == 1) {
            if (c == 3) return 1u;
            return static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(byte_at(a, e, 2 * c) | byte_at(a, e, 2 * c + 1) << 8)));
        }
        if (a == 2) return c < 2 ? u(0.375f * float(e) - 2.0f * float(c)) : c == 3 ? u(1.0f) : 0u;
        if (c >= 2) return c == 3 ? u(1.0f) : 0u;
        return u(static_cast<float>(static_cast<int8_t>(byte_at(a, e, c))));
    };
    Env e;
    Opts op;
    op.tol = 1e-6f;
    run_vs("vs formats", m, k, e, op, expect, bytes);
}

void t_vs_tex_cf() {
    sh::Module m;
    m.stage = sh::Stage::kVertex;
    const uint32_t a0 = m.input(sh::Sem::kGeneric, 0);
    const uint32_t p = m.output(sh::Sem::kPosition, 0), v0 = m.output(sh::Sem::kGeneric, 0);
    const uint32_t t = m.temp(), c = m.temp();
    m.sampler(1, sh::TexTarget::k2D);
    sh::Inst& in = m.emit(Op::kTex, D(t), I(a0));
    in.unit = 1;
    m.emit(Op::kSlt, D(c), I(a0), sh::msrc(m.imm_f(0, 0, 0, 0)));
    m.emit(Op::kIf, {}, X(c));
    m.emit(Op::kMul, D(t, 0x3), R(t), sh::msrc(m.imm_f(-1, -1, -1, -1)));
    m.emit(Op::kEndIf);
    m.emit(Op::kFloor, D(t, 0x8), I(a0));
    m.emit(Op::kMov, O(p), R(t));
    m.emit(Op::kMov, O(v0), I(a0));
    Key k;
    k.attribs[0].used = true, k.attribs[0].stride = 16;
    Env e;
    Opts op;
    op.tol = 1e-5f;
    run_vs("vs tex cf", m, k, e, op);
}

} // namespace

int main(int argc, char** argv) {
    int randoms = 400;
    for (int i = 1; i < argc; ++i) {
        if (!std::strcmp(argv[i], "-v")) verbose = true;
        else if (!std::strcmp(argv[i], "-s") && i + 1 < argc) only_seed = std::atoi(argv[++i]);
        else randoms = std::atoi(argv[i]);
    }
    if (!only_seed) {
        t_fs_const();
        t_fs_varyings();
        t_fs_float_ops();
        t_fs_int_ops();
        t_fs_idiv();
        t_fs_cf();
        t_fs_loop();
        t_fs_discard();
        t_fs_uniforms();
        t_fs_swizzle_alias();
        t_fs_arrays();
        t_fs_tex();
        t_fs_builtins();
        t_fs_multi_rt();
        t_fs_pressure();
        t_vs_basic();
        t_vs_pressure();
        t_lod_bias();
        t_fs_tex_ops();
        for (uint32_t mode = 0; mode < 4; ++mode) t_fs_storage(mode);
        t_fs_early();
        t_vs_storage();
        t_fs_atomics();
        t_images_all();
        t_cs_all();
        t_lir_growth();
        t_cull_distances();
        t_clip_distances();
        t_alpha_coverage();
        t_vs_points();
        t_vs_formats();
        t_vs_tex_cf();
    }
    t_random(randoms);
    const double rate = mut_tried ? double(mut_detected) / double(mut_tried) : 0.0;
    const double rrate = rmut_tried ? double(rmut_detected) / double(rmut_tried) : 0.0;
    std::printf("mutation check: %d of %d bit flips in directed tests detected (%.0f%%), %d of %d in random programs (%.0f%%)\n",
                mut_detected, mut_tried, rate * 100.0, rmut_detected, rmut_tried, rrate * 100.0);
    if (verbose)
        for (auto& [k, n] : survivors) std::printf("  survivor opcode byte %02x bit %u: %d\n", k.first, k.second, n);
    ++checks;
    if (!only_seed && (mut_tried < 100 || rate < 0.85)) {
        ++failures;
        std::printf("FAIL mutation check: directed detection rate below 85%% or too few mutations\n");
    }
    ++checks;
    if (!only_seed && randoms >= 400 && (rmut_tried < 1000 || rrate < 0.8)) {
        ++failures;
        std::printf("FAIL mutation check: random program detection rate below 80%% or too few mutations\n");
    }
    std::printf("cg_test: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
