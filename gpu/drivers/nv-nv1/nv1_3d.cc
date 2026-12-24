// NVIDIA NV1: fixed-function triangles as solid triangles and texture patches with texels shaded by the CPU (§14K),
// textures, clears and copies
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "core/fixed.h"
#include "core/shader/fmath.h"
#include "core/util/sw_fmt.h"
#include "drivers/common/fixed_util.h"
#include "drivers/nv-nv1/nv1_internal.h"

namespace fb::nv1 {

namespace fm = gpu::fmath;
using abi::PipeBlendFactor;
using abi::PipeCompare;
using abi::PipeEnvOp;
using abi::PipeEnvSrc;
using abi::PipeTexTarget;
using abi::PipeWrap;
using fixed::note;

namespace {

constexpr uint32_t bit(auto e) { return 1u << static_cast<uint32_t>(e); }

constexpr float kTol = 0.75f;                           // patch against the exact projection, pixels
constexpr float kTexPx = 1.0f, kShadePx = 2.0f;         // pixels per cell of textured and of shaded patches
constexpr float kCpMin = -2048.0f, kCpMax = 2047.9375f; // S12.4 control points
constexpr uint32_t kMaxCells = 256, kSplitDepth = 6, kRangeDepth = 24;
constexpr float kSplitMinPx = 6.0f, kSplitGain = 0.75f;
constexpr uint32_t kSplitWasteMin = 256;
constexpr uint32_t kEdgeNone = 8; // no neighbour edge code
constexpr uint32_t kKey = 0x0401; // X1R5G5B5 of keyed texels
constexpr uint32_t kUnits = 2, kAttrs = 8 + 4 * kUnits; // colour, secondary colour and fog, s t r q per unit
constexpr uint32_t kMaxTexLog2 = 11, kMaxLevels = kMaxTexLog2 + 1;
constexpr int32_t kSolidMax = 8192; // S16 vertices of the solid classes the engine sets up

// --- textures: levels of tight rows, 8 byte aligned ---

uint32_t tex_bytes(PipeFmt f) {
    switch (f) {
    case PipeFmt::kB8G8R8A8Unorm:
    case PipeFmt::kR8G8B8A8Unorm: return 4;
    case PipeFmt::kB5G6R5Unorm:
    case PipeFmt::kB4G4R4A4Unorm:
    case PipeFmt::kB5G5R5A1Unorm:
    case PipeFmt::kR8G8Unorm: return 2;
    case PipeFmt::kR8Unorm: return 1;
    default: return 0;
    }
}

struct Layout {
    uint64_t off[kMaxLevels + 1] = {};
    uint32_t w[kMaxLevels] = {}, h[kMaxLevels] = {};
    bool init(PipeFmt f, uint32_t width, uint32_t height, uint32_t levels) {
        const uint32_t cpp = tex_bytes(f);
        if (!cpp || !width || !height || !levels || levels > kMaxLevels) return false;
        for (uint32_t l = 0; l < levels; ++l) {
            w[l] = width >> l ? width >> l : 1u, h[l] = height >> l ? height >> l : 1u;
            off[l + 1] = (off[l] + uint64_t{w[l]} * cpp * h[l] + 7u) & ~7ull;
        }
        return true;
    }
};

void unpack(PipeFmt f, const uint8_t* p, float o[4]) {
    namespace sw = gpu::sw;
    switch (f) {
    case PipeFmt::kB8G8R8A8Unorm: sw::Px<PipeFmt::kB8G8R8A8Unorm>::unpack(p, o); break;
    case PipeFmt::kR8G8B8A8Unorm: sw::Px<PipeFmt::kR8G8B8A8Unorm>::unpack(p, o); break;
    case PipeFmt::kB5G6R5Unorm: sw::Px<PipeFmt::kB5G6R5Unorm>::unpack(p, o); break;
    case PipeFmt::kB4G4R4A4Unorm: sw::Px<PipeFmt::kB4G4R4A4Unorm>::unpack(p, o); break;
    case PipeFmt::kB5G5R5A1Unorm: sw::Px<PipeFmt::kB5G5R5A1Unorm>::unpack(p, o); break;
    case PipeFmt::kR8G8Unorm: sw::Px<PipeFmt::kR8G8Unorm>::unpack(p, o); break;
    default: sw::Px<PipeFmt::kR8Unorm>::unpack(p, o); break;
    }
}

// A bound texture as the texel shader reads it
struct Unit {
    bool on = false, rect = false, one_d = false;
    const uint8_t* base = nullptr;
    PipeFmt fmt = PipeFmt::kNone;
    uint32_t cpp = 0, first = 0, last = 0; // levels sampled
    Layout lay;
    const pipe::Sampler* samp = nullptr;
    const abi::PipeTexEnv* env = nullptr;
    uint8_t swz[4] = {};
    float border[4] = {};
};

// GL texel index of i on an axis of n texels; -1: the border
int32_t wrap(PipeWrap w, int32_t i, int32_t n) {
    switch (w) {
    case PipeWrap::kRepeat: return ((i % n) + n) % n;
    case PipeWrap::kMirroredRepeat: {
        const int32_t p = ((i % (2 * n)) + 2 * n) % (2 * n);
        return p < n ? p : 2 * n - 1 - p;
    }
    case PipeWrap::kMirrorClampToEdge: {
        const int32_t m = i < 0 ? -1 - i : i;
        return m < n ? m : n - 1;
    }
    case PipeWrap::kClampToBorder:
    case PipeWrap::kClamp: return i < 0 || i >= n ? -1 : i;
    default: return i < 0 ? 0 : i >= n ? n - 1 : i;
    }
}

void fetch(const Unit& u, uint32_t l, int32_t x, int32_t y, float o[4]) {
    if (x < 0 || y < 0) {
        for (int c = 0; c < 4; ++c) o[c] = u.border[c];
        return;
    }
    float t[4];
    unpack(u.fmt, u.base + u.lay.off[l] + (uint64_t{static_cast<uint32_t>(y)} * u.lay.w[l] + static_cast<uint32_t>(x)) * u.cpp, t);
    for (int c = 0; c < 4; ++c) o[c] = u.swz[c] < 4 ? t[u.swz[c]] : u.swz[c] == abi::kPipeSwz1 ? 1.0f : 0.0f;
}

void sample_level(const Unit& u, uint32_t l, abi::PipeFilter f, float s, float t, float o[4]) {
    const int32_t w = static_cast<int32_t>(u.lay.w[l]), h = static_cast<int32_t>(u.lay.h[l]);
    float x = u.rect ? s * static_cast<float>(w) / static_cast<float>(u.lay.w[0]) : s * static_cast<float>(w);
    float y = u.one_d ? 0.5f : u.rect ? t * static_cast<float>(h) / static_cast<float>(u.lay.h[0]) : t * static_cast<float>(h);
    const PipeWrap ws = u.samp->wrap[0], wt = u.one_d ? PipeWrap::kClampToEdge : u.samp->wrap[1];
    if (ws == PipeWrap::kClamp) x = fm::clamp(x, 0.0f, static_cast<float>(w));
    if (wt == PipeWrap::kClamp) y = fm::clamp(y, 0.0f, static_cast<float>(h));
    x = fm::clamp(x, -1e6f, 1e6f), y = fm::clamp(y, -1e6f, 1e6f);
    if (f == abi::PipeFilter::kNearest) { // GL_CLAMP takes the edge texels then
        const PipeWrap ns = ws == PipeWrap::kClamp ? PipeWrap::kClampToEdge : ws, nt = wt == PipeWrap::kClamp ? PipeWrap::kClampToEdge : wt;
        return fetch(u, l, wrap(ns, fm::ifloor(x), w), wrap(nt, fm::ifloor(y), h), o);
    }
    const float fx = x - 0.5f, fy = y - 0.5f;
    const int32_t x0 = fm::ifloor(fx), y0 = fm::ifloor(fy);
    const float ax = fx - static_cast<float>(x0), ay = fy - static_cast<float>(y0);
    float t00[4], t10[4], t01[4], t11[4];
    const int32_t i0 = wrap(ws, x0, w), i1 = wrap(ws, x0 + 1, w), j0 = wrap(wt, y0, h), j1 = wrap(wt, y0 + 1, h);
    fetch(u, l, i0, j0, t00), fetch(u, l, i1, j0, t10), fetch(u, l, i0, j1, t01), fetch(u, l, i1, j1, t11);
    for (int c = 0; c < 4; ++c)
        o[c] = (1.0f - ay) * ((1.0f - ax) * t00[c] + ax * t10[c]) + ay * ((1.0f - ax) * t01[c] + ax * t11[c]);
}

// GL level selection of a level of detail
void sample(const Unit& u, float s, float t, float lambda, float o[4]) {
    const pipe::Sampler& sp = *u.samp;
    lambda = fm::clamp(lambda + sp.lod_bias, sp.min_lod, sp.max_lod);
    if (lambda <= 0.0f || sp.mip == abi::PipeMipFilter::kNone || u.first == u.last)
        return sample_level(u, u.first, lambda <= 0.0f ? sp.mag : tnl::min_filter(sp), s, t, o);
    const float top = static_cast<float>(u.last - u.first);
    if (sp.mip == abi::PipeMipFilter::kNearest) {
        const float d = lambda <= 0.5f ? 0.0f : fm::ceil(lambda + 0.5f) - 1.0f;
        return sample_level(u, u.first + static_cast<uint32_t>(fm::min(d, top)), sp.min, s, t, o);
    }
    if (lambda >= top) return sample_level(u, u.last, sp.min, s, t, o);
    const float fl = fm::floor(lambda), fr = lambda - fl;
    const uint32_t l = u.first + static_cast<uint32_t>(fl);
    float a[4], b[4];
    sample_level(u, l, sp.min, s, t, a), sample_level(u, l + 1, sp.min, s, t, b);
    for (int c = 0; c < 4; ++c) o[c] = a[c] + fr * (b[c] - a[c]);
}

// --- the texture environment ---

void env_arg(uint32_t src, uint32_t operand, bool alpha, uint32_t unit, const float (*tex)[4], const float* prim, const float* prev,
             const float* constant, float o[4]) {
    const float* v = src == static_cast<uint32_t>(PipeEnvSrc::kTexture)    ? tex[unit]
                     : src == static_cast<uint32_t>(PipeEnvSrc::kConstant) ? constant
                     : src == static_cast<uint32_t>(PipeEnvSrc::kPrimary)  ? prim
                     : src >= static_cast<uint32_t>(PipeEnvSrc::kTexture0) ? tex[(src - static_cast<uint32_t>(PipeEnvSrc::kTexture0)) % kUnits]
                                                                           : prev;
    const bool inv = operand & 1u, from_alpha = alpha || operand >= 2u;
    for (int c = 0; c < 4; ++c) {
        const float x = from_alpha ? v[3] : v[c];
        o[c] = inv ? 1.0f - x : x;
    }
}

float env_op(uint32_t op, const float a[3][4], int c) {
    switch (static_cast<PipeEnvOp>(op)) {
    case PipeEnvOp::kReplace: return a[0][c];
    case PipeEnvOp::kModulate: return a[0][c] * a[1][c];
    case PipeEnvOp::kAdd: return a[0][c] + a[1][c];
    case PipeEnvOp::kAddSigned: return a[0][c] + a[1][c] - 0.5f;
    case PipeEnvOp::kInterpolate: return a[0][c] * a[2][c] + a[1][c] * (1.0f - a[2][c]);
    case PipeEnvOp::kSubtract: return a[0][c] - a[1][c];
    case PipeEnvOp::kDot3Rgb:
    case PipeEnvOp::kDot3Rgba:
        return 4.0f * ((a[0][0] - 0.5f) * (a[1][0] - 0.5f) + (a[0][1] - 0.5f) * (a[1][1] - 0.5f) + (a[0][2] - 0.5f) * (a[1][2] - 0.5f));
    default: return a[0][c];
    }
}

void env(const abi::PipeTexEnv& e, uint32_t unit, const float (*tex)[4], const float* prim, float prev[4]) {
    float rgb[3][4], al[3][4], out[4];
    for (uint32_t k = 0; k < 3; ++k) {
        env_arg(e.src_rgb[k], e.operand_rgb[k], false, unit, tex, prim, prev, e.constant, rgb[k]);
        env_arg(e.src_a[k], e.operand_a[k], true, unit, tex, prim, prev, e.constant, al[k]);
    }
    for (int c = 0; c < 3; ++c) out[c] = env_op(e.op_rgb, rgb, c) * static_cast<float>(1u << (e.shift_rgb & 3u));
    out[3] = e.op_rgb == static_cast<uint32_t>(PipeEnvOp::kDot3Rgba) ? out[0] : env_op(e.op_a, al, 3) * static_cast<float>(1u << (e.shift_a & 3u));
    for (int c = 0; c < 4; ++c) prev[c] = fm::clamp(out[c], 0.0f, 1.0f);
}

// in 8 bits, as the fixed-function cards compare
bool alpha_pass(PipeCompare f, float af, float rf) {
    const int a = fm::iround(fm::clamp(af, 0.0f, 1.0f) * 255.0f), ref = fm::iround(fm::clamp(rf, 0.0f, 1.0f) * 255.0f);
    switch (f) {
    case PipeCompare::kNever: return false;
    case PipeCompare::kLess: return a < ref;
    case PipeCompare::kEqual: return a == ref;
    case PipeCompare::kLessEqual: return a <= ref;
    case PipeCompare::kGreater: return a > ref;
    case PipeCompare::kNotEqual: return a != ref;
    case PipeCompare::kGreaterEqual: return a >= ref;
    default: return true;
    }
}

uint32_t x1r5g5b5(const float c[4]) {
    return gpu::sw::unorm(c[0], 31) << 10 | gpu::sw::unorm(c[1], 31) << 5 | gpu::sw::unorm(c[2], 31);
}

// --- patch geometry (§14B.1): parameter a along a strip, b across; A B C D blended, D = C for triangles ---

struct PV {
    float x, y, w; // canvas position, clip w
    float a[kAttrs];
};
struct Prim {
    const PV* v[4];
};
struct Patch {
    float a0, a1, b0, b1;
    bool quad;
    uint32_t wlog, hlog;
    float cp[9][2];
};

void weights(float a, float b, float w[4]) { w[0] = (1.0f - a) * (1.0f - b), w[1] = a * (1.0f - b), w[2] = a * b, w[3] = (1.0f - a) * b; }

void point(const Prim& p, float a, float b, float o[2]) {
    float w[4], X = 0.0f, Y = 0.0f, W = 0.0f;
    weights(a, b, w);
    for (int k = 0; k < 4; ++k) {
        const float iw = w[k] * p.v[k]->w;
        X += iw * p.v[k]->x, Y += iw * p.v[k]->y, W += iw;
    }
    o[0] = X / W, o[1] = Y / W;
}

// Attributes are linear in the parameters: perspective correct
void attrs(const Prim& p, float a, float b, float o[kAttrs]) {
    float w[4];
    weights(a, b, w);
    for (uint32_t i = 0; i < kAttrs; ++i) o[i] = w[0] * p.v[0]->a[i] + w[1] * p.v[1]->a[i] + w[2] * p.v[2]->a[i] + w[3] * p.v[3]->a[i];
}

uint32_t cells_log2(float len, float px_per_cell) {
    const float n = len / px_per_cell;
    if (!(n > 4.0f)) return kSubdivMinLog;
    const int32_t l = fm::ifloor(fm::log2(n) + 0.5f);
    return l < static_cast<int32_t>(kSubdivMinLog) ? kSubdivMinLog : l > static_cast<int32_t>(kSubdivMaxLog) ? kSubdivMaxLog : static_cast<uint32_t>(l);
}

// Control points: bilinear P0 (a0,b0), P1 (a0,b1), P2 (a1,b0), P3 (a1,b1); quadratic P[m + 3n] at (a0 + n/2 da, b0 + m/2 db)
void cp_param(const Patch& pt, uint32_t k, float& a, float& b) {
    if (!pt.quad) {
        a = k & 2u ? pt.a1 : pt.a0, b = k & 1u ? pt.b1 : pt.b0;
        return;
    }
    a = pt.a0 + 0.5f * static_cast<float>(k / 3) * (pt.a1 - pt.a0), b = pt.b0 + 0.5f * static_cast<float>(k % 3) * (pt.b1 - pt.b0);
}

void control_points(const Prim& p, Patch& pt) {
    for (uint32_t k = 0; k < (pt.quad ? 9u : 4u); ++k) {
        float a, b;
        cp_param(pt, k, a, b);
        point(p, a, b, pt.cp[k]);
    }
}

// The engine's position of local parameters (u, v): the quadratic patch is the Lagrange basis through start, middle, end
void patch_eval(const Patch& pt, float u, float v, float o[2]) {
    for (int i = 0; i < 2; ++i) {
        if (!pt.quad) {
            o[i] = (1.0f - v) * ((1.0f - u) * pt.cp[0][i] + u * pt.cp[2][i]) + v * ((1.0f - u) * pt.cp[1][i] + u * pt.cp[3][i]);
            continue;
        }
        const float lu[3] = {2.0f * (u - 0.5f) * (u - 1.0f), -4.0f * u * (u - 1.0f), 2.0f * u * (u - 0.5f)};
        const float lv[3] = {2.0f * (v - 0.5f) * (v - 1.0f), -4.0f * v * (v - 1.0f), 2.0f * v * (v - 0.5f)};
        float s = 0.0f;
        for (int n = 0; n < 3; ++n)
            for (int m = 0; m < 3; ++m) s += lu[n] * lv[m] * pt.cp[m + 3 * n][i];
        o[i] = s;
    }
}

float dist(const float a[2], const float b[2]) { return fm::sqrt((a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1])); }

float patch_error(const Prim& p, const Patch& pt) {
    constexpr float q[3] = {0.25f, 0.5f, 0.75f};
    float err = 0.0f;
    for (float qb : q)
        for (float qa : q) {
            float e[2], h[2];
            point(p, pt.a0 + qa * (pt.a1 - pt.a0), pt.b0 + qb * (pt.b1 - pt.b0), e);
            patch_eval(pt, qa, qb, h);
            err = fm::max(err, dist(e, h));
        }
    return err;
}

// Projected corners and midpoints, and the lengths along a and b
void extent(const Prim& p, const Patch& pt, float c[3][3][2], float& la, float& lb) {
    const float am = 0.5f * (pt.a0 + pt.a1), bm = 0.5f * (pt.b0 + pt.b1);
    for (int i = 0; i < 3; ++i) {
        const float b = i == 0 ? pt.b0 : i == 1 ? bm : pt.b1;
        point(p, pt.a0, b, c[i][0]), point(p, am, b, c[i][1]), point(p, pt.a1, b, c[i][2]);
    }
    la = lb = 0.0f;
    for (int i = 0; i < 3; ++i) {
        la = fm::max(la, dist(c[i][0], c[i][1]) + dist(c[i][1], c[i][2]));
        lb = fm::max(lb, dist(c[0][i], c[1][i]) + dist(c[1][i], c[2][i]));
    }
}

uint32_t grid_cells(float la, float lb, float density) { return 1u << (cells_log2(la, density) + cells_log2(lb, density)); }

// Narrowing patches waste cells of a grid sized by the longest row: 1 splits a, 2 splits b, 0 keeps it
uint32_t split_waste(const float c[3][3][2], float la, float lb, float density) {
    const uint32_t cells = grid_cells(la, lb, density);
    if (cells <= kSplitWasteMin) return 0;
    float ra[3], cb[3], h0[3], h1[3], w0[3], w1[3];
    for (int i = 0; i < 3; ++i) {
        w0[i] = dist(c[i][0], c[i][1]), w1[i] = dist(c[i][1], c[i][2]);
        h0[i] = dist(c[0][i], c[1][i]), h1[i] = dist(c[1][i], c[2][i]);
        ra[i] = w0[i] + w1[i], cb[i] = h0[i] + h1[i];
    }
    auto max3 = [](const float* v) { return fm::max(v[0], fm::max(v[1], v[2])); };
    const uint32_t by_b = grid_cells(fm::max(ra[0], ra[1]), max3(h0), density) + grid_cells(fm::max(ra[1], ra[2]), max3(h1), density);
    const uint32_t by_a = grid_cells(max3(w0), fm::max(cb[0], cb[1]), density) + grid_cells(max3(w1), fm::max(cb[1], cb[2]), density);
    if (by_b <= by_a && static_cast<float>(by_b) <= kSplitGain * static_cast<float>(cells)) return 2;
    if (by_a < by_b && static_cast<float>(by_a) <= kSplitGain * static_cast<float>(cells)) return 1;
    return 0;
}

// --- a draw ---

struct Draw {
    Nv1Dev* d;
    const pipe::State* st;
    const pipe::Fixed* ff;
    Canvas c;                 // the target
    float cx0, cy0, cx1, cy1; // its visible part, canvas coordinates
    Unit unit[kUnits];
    uint32_t units = 0;
    bool fog = false, sum = false, alpha_test = false, keyed = false, failed = false;
    float fog_color[3] = {};
    uint32_t op = 0;      // operation of the context words
    bool blend = false;   // beta from the source alpha
    bool beta_const = false;
    float beta = 1.0f;    // constant beta
    float density = kShadePx;
    float lambda[kUnits] = {};
};

// The fragment colour of the attributes at a point; false: the alpha test fails
bool shade(const Draw& g, const float* a, float out[4]) {
    float prim[4], tex[kUnits][4] = {};
    for (int c = 0; c < 4; ++c) prim[c] = fm::clamp(a[c], 0.0f, 1.0f), out[c] = prim[c];
    for (uint32_t u = 0; u < g.units; ++u) {
        if (!g.unit[u].on) continue;
        const float* t = a + 8 + 4 * u;
        const float q = t[3] != 0.0f ? t[3] : 1.0f;
        sample(g.unit[u], t[0] / q, t[1] / q, g.lambda[u], tex[u]);
    }
    for (uint32_t u = 0; u < g.units; ++u)
        if (g.unit[u].on) env(*g.unit[u].env, u, tex, prim, out);
    if (g.sum)
        for (int c = 0; c < 3; ++c) out[c] = fm::min(out[c] + fm::clamp(a[4 + c], 0.0f, 1.0f), 1.0f);
    if (g.fog) {
        const float f = fm::clamp(a[7], 0.0f, 1.0f);
        for (int c = 0; c < 3; ++c) out[c] = f * out[c] + (1.0f - f) * g.fog_color[c];
    }
    return !g.alpha_test || alpha_pass(g.ff->alpha_func, out[3], g.ff->alpha_ref);
}

uint32_t s1d31(float b) { return !(b > 0.0f) ? 0u : b >= 1.0f ? 0x7fffffffu : static_cast<uint32_t>(static_cast<double>(b) * 2147483647.0); }
uint32_t s1d15(float b) { return !(b > 0.0f) ? 0u : b >= 1.0f ? 0x7fffu : static_cast<uint32_t>(fm::iround(b * 32767.0f)); }

uint32_t xy12d4(float x, float y) {
    auto fix = [](float f) { return fm::iround(fm::clamp(f * 16.0f, -32768.0f, 32767.0f)); };
    return yx(fix(x), fix(y));
}

// Texel coordinates of a unit at a point of the parameters, in texels of the base level
void unit_uv(const Draw& g, uint32_t u, const float* a, float o[2]) {
    const Unit& un = g.unit[u];
    const float* t = a + 8 + 4 * u;
    const float q = t[3] != 0.0f ? t[3] : 1.0f;
    o[0] = t[0] / q * (un.rect ? 1.0f : static_cast<float>(un.lay.w[un.first]));
    o[1] = un.one_d ? 0.0f : t[1] / q * (un.rect ? 1.0f : static_cast<float>(un.lay.h[un.first]));
}

// GL's level of detail from the texel coordinates at three screen points: the longer derivative of x and y
float lod(const float* p0, const float* p1, const float* p2, const float* t0, const float* t1, const float* t2) {
    const float ax = p1[0] - p0[0], ay = p1[1] - p0[1], bx = p2[0] - p0[0], by = p2[1] - p0[1], det = ax * by - ay * bx;
    if (!(fm::fabs(det) > 1e-9f)) return 1000.0f;
    const float ua = t1[0] - t0[0], va = t1[1] - t0[1], ub = t2[0] - t0[0], vb = t2[1] - t0[1];
    // d(uv)/dx and d(uv)/dy through the inverse of the screen edges
    const float ux = (ua * by - ub * ay) / det, vx = (va * by - vb * ay) / det, uy = (ub * ax - ua * bx) / det, vy = (vb * ax - va * bx) / det;
    const float rho2 = fm::max(ux * ux + vx * vx, uy * uy + vy * vy);
    return rho2 > 1e-24f ? 0.5f * fm::log2(rho2) : -40.0f;
}

// One patch: texels at the cell centres, betas at the control points
void emit_patch(Draw& g, const Prim& p, Patch& pt) {
    Nv1Dev* d = g.d;
    float la, lb, c[3][3][2];
    extent(p, pt, c, la, lb);
    pt.wlog = cells_log2(la, g.density), pt.hlog = cells_log2(lb, g.density);
    const uint32_t W = 1u << pt.wlog, H = 1u << pt.hlog, n = W * H, ncp = pt.quad ? 9u : 4u;
    const uint32_t stride = 2 + 2 * kUnits, row = (W + 1) * stride;
    if (!d->texel_buf.resize(n / 2) || (g.units && !d->grid.resize(size_t{row} * (H + 1)))) {
        g.failed = true;
        return;
    }
    // screen positions and texel coordinates at the cell corners, for a level of detail per cell
    float* grid = d->grid.data();
    for (uint32_t j = 0; g.units && j <= H; ++j)
        for (uint32_t i = 0; i <= W; ++i) {
            float* c = grid + j * row + i * stride, a[kAttrs];
            const float pa = pt.a0 + static_cast<float>(i) / static_cast<float>(W) * (pt.a1 - pt.a0), pb = pt.b0 + static_cast<float>(j) / static_cast<float>(H) * (pt.b1 - pt.b0);
            point(p, pa, pb, c), attrs(p, pa, pb, a);
            for (uint32_t u = 0; u < g.units; ++u)
                if (g.unit[u].on) unit_uv(g, u, a, c + 2 + 2 * u);
        }
    uint32_t* buf = d->texel_buf.data();
    bool keyed = false;
    const float da = pt.a1 - pt.a0, db = pt.b1 - pt.b0;
    for (uint32_t j = 0; j < H; ++j) {
        const float b = pt.b0 + (static_cast<float>(j) + 0.5f) / static_cast<float>(H) * db;
        for (uint32_t i = 0; i < W; ++i) {
            float a[kAttrs], rgba[4];
            attrs(p, pt.a0 + (static_cast<float>(i) + 0.5f) / static_cast<float>(W) * da, b, a);
            for (uint32_t u = 0; u < g.units; ++u) {
                if (!g.unit[u].on) continue;
                const float *c0 = grid + j * row + i * stride, *c1 = c0 + stride, *c2 = c0 + row;
                g.lambda[u] = lod(c0, c1, c2, c0 + 2 + 2 * u, c1 + 2 + 2 * u, c2 + 2 + 2 * u);
            }
            uint32_t v;
            if (!shade(g, a, rgba) || (g.blend && !g.beta_const && rgba[3] <= 0.5f / 255.0f)) {
                v = kKey, keyed = true;
            } else {
                v = x1r5g5b5(rgba);
                if (v == kKey) v ^= 1u; // a texel of the key colour that is drawn
            }
            const uint32_t k = j * W + i;
            if (k & 1u) buf[k >> 1] |= v << 16;
            else buf[k >> 1] = v;
        }
    }
    // betas of the source alpha at the control points: constant or interpolated by the _BETA classes
    uint32_t betas[9] = {};
    bool vary = false;
    if (g.blend && !g.beta_const) {
        for (uint32_t k = 0; k < ncp; ++k) {
            float a, b, at[kAttrs], rgba[4];
            cp_param(pt, k, a, b);
            attrs(p, a, b, at);
            (void)shade(g, at, rgba);
            betas[k] = s1d15(rgba[3]);
            vary |= betas[k] != betas[0];
        }
    }
    uint32_t op = g.op;
    if (g.blend && !g.beta_const && !vary) {
        if (betas[0] == 0) return; // nothing of it shows
        if (betas[0] == 0x7fffu) op = (op & ~0x1fu) | kOpPlain;
        else gr_set(d, kGrBetaReg, betas[0] << 16 | betas[0] << 1);
    }
    if (keyed) op |= kOpColorKey;
    const uint32_t cls = pt.quad ? (vary ? kHwTexQuadraticBeta : kHwTexQuadratic) : (vary ? kHwTexBilinearBeta : kHwTexBilinear);
    const uint32_t ctx = ctx_word(cls, kFmtX1R5G5B5, op);
    uint32_t words[9];
    for (uint32_t k = 0; k < ncp; ++k) words[k] = xy12d4(pt.cp[k][0], pt.cp[k][1]);
    bool ok = chan_write1(d, ctx, kMthdSubdivide, subdivide(pt.hlog, pt.wlog, kEdgeNone)) && chan_write(d, ctx, kMthdControlPoint12d4, words, ncp);
    if (ok && vary) {
        uint32_t bw[5];
        for (uint32_t k = 0; k < (ncp + 1) / 2; ++k) bw[k] = betas[2 * k] | (2 * k + 1 < ncp ? betas[2 * k + 1] << 16 : 0u);
        ok = chan_write(d, ctx, kMthdControlBeta, bw, (ncp + 1) / 2);
    }
    for (uint32_t i = 0; ok && i < n / 2; i += kStreamWords) ok = chan_write(d, ctx, kMthdTexel, buf + i, n / 2 - i < kStreamWords ? n / 2 - i : kStreamWords);
    if (!ok) g.failed = true;
    ++d->patches, d->texels += n;
}

void split(Draw& g, const Prim& p, float a0, float a1, float b0, float b1, uint32_t depth) {
    if (g.failed) return;
    Patch pt{};
    pt.a0 = a0, pt.a1 = a1, pt.b0 = b0, pt.b1 = b1;
    float c[3][3][2], la, lb;
    extent(p, pt, c, la, lb);
    // the edges are straight: the corners bound the patch
    float x0 = c[0][0][0], x1 = x0, y0 = c[0][0][1], y1 = y0;
    for (int i = 1; i < 4; ++i) {
        const float* q = c[(i >> 1) * 2][(i & 1) * 2];
        x0 = fm::min(x0, q[0]), x1 = fm::max(x1, q[0]), y0 = fm::min(y0, q[1]), y1 = fm::max(y1, q[1]);
    }
    if (!(x1 >= g.cx0 && y1 >= g.cy0 && x0 <= g.cx1 && y0 <= g.cy1)) return;
    const bool outside = x0 < kCpMin || y0 < kCpMin || x1 > kCpMax || y1 > kCpMax;
    if (outside && depth >= kRangeDepth) return;
    const float max_len = static_cast<float>(kMaxCells) * g.density;
    bool sa = la > max_len || (outside && la >= 0.5f * lb), sb = lb > max_len || (outside && lb >= 0.5f * la);
    if (!sa && !sb && depth < kSplitDepth) {
        const uint32_t w = split_waste(c, la, lb, g.density);
        sa = w == 1, sb = w == 2;
    }
    if (!sa && !sb) {
        control_points(p, pt);
        if (patch_error(p, pt) <= kTol) return emit_patch(g, p, pt);
        pt.quad = true;
        control_points(p, pt);
        if (depth >= kSplitDepth || patch_error(p, pt) <= kTol || (la < kSplitMinPx && lb < kSplitMinPx)) return emit_patch(g, p, pt);
        sa = la >= kSplitMinPx, sb = lb >= kSplitMinPx;
    }
    const float am = 0.5f * (a0 + a1), bm = 0.5f * (b0 + b1);
    if (sa && sb) {
        split(g, p, a0, am, b0, bm, depth + 1), split(g, p, am, a1, b0, bm, depth + 1);
        split(g, p, a0, am, bm, b1, depth + 1), split(g, p, am, a1, bm, b1, depth + 1);
    } else if (sa) {
        split(g, p, a0, am, b0, b1, depth + 1), split(g, p, am, a1, b0, b1, depth + 1);
    } else {
        split(g, p, a0, a1, b0, bm, depth + 1), split(g, p, a0, a1, bm, b1, depth + 1);
    }
}

// A pixel coordinate of the solid classes: 1/16 against noise, then the pixel the point lies in
int32_t px_floor(float f) { return fm::ifloor(static_cast<float>(fm::iround(f * 16.0f)) / 16.0f); }

// A flat triangle without texture in TRIANGLE
void solid(Draw& g, const PV* const v[3]) {
    float rgba[4];
    if (!shade(g, v[0]->a, rgba)) return;
    uint32_t op = g.op;
    if (g.blend && !g.beta_const) {
        const uint32_t b = s1d15(rgba[3]);
        if (!b) return;
        if (b == 0x7fffu) op = (op & ~0x1fu) | kOpPlain;
        else gr_set(g.d, kGrBetaReg, s1d31(rgba[3]));
    }
    int32_t xy[3][2];
    for (int k = 0; k < 3; ++k) {
        xy[k][0] = px_floor(v[k]->x), xy[k][1] = px_floor(v[k]->y);
        if (xy[k][0] < -kSolidMax || xy[k][0] > kSolidMax || xy[k][1] < -kSolidMax || xy[k][1] > kSolidMax) return;
    }
    const uint32_t ctx = ctx_word(kHwTriangle, kFmtX1R5G5B5, op);
    const uint32_t w[3] = {yx(xy[0][0], xy[0][1]), yx(xy[1][0], xy[1][1]), yx(xy[2][0], xy[2][1])};
    if (!chan_write1(g.d, ctx, kMthdColor, x1r5g5b5(rgba)) || !chan_write(g.d, ctx, kMthdTriangle, w, 3)) g.failed = true;
    ++g.d->solids;
}

void triangle(Draw& g, const PV* v[3]) {
    bool flat = !g.units;
    for (int k = 1; flat && k < 3; ++k)
        for (uint32_t i = 0; flat && i < 8; ++i) flat = v[k]->a[i] == v[0]->a[i];
    ++g.d->triangles;
    if (flat) return solid(g, v);
    // the longest edge is the base A B, the apex C = D
    float best = -1.0f;
    int base = 0;
    for (int k = 0; k < 3; ++k) {
        const PV* p = v[k];
        const PV* q = v[(k + 1) % 3];
        const float l = (p->x - q->x) * (p->x - q->x) + (p->y - q->y) * (p->y - q->y);
        if (l > best) best = l, base = k;
    }
    const Prim p{{v[base], v[(base + 1) % 3], v[(base + 2) % 3], v[(base + 2) % 3]}};
    split(g, p, 0.0f, 1.0f, 0.0f, 1.0f, 0);
}

// Start of a colour surface at the screen pitch
bool surface_at(const Nv1Dev* d, const pipe::Surface& s, uint64_t& start) {
    if (s.samples > 1 || s.layer || s.level || pipe::fmt_info(s.fmt).bytes != d->cpp) return false;
    if (s.tiling == kTilingCanvas) start = canvas_start(d, s.mem.vram);
    else if (!s.tiling && s.pitch == d->base.pitch) start = s.mem.vram;
    else return false;
    return start + uint64_t{d->base.pitch} * s.height <= d->inst_lo;
}

bool init_unit(Draw& g, uint32_t u) {
    const pipe::TexBinding& tb = g.st->tex[1][u];
    const pipe::Texture& t = tb.tex;
    Unit& un = g.unit[u];
    un.on = true, un.fmt = t.fmt, un.cpp = tex_bytes(t.fmt), un.samp = &tb.samp, un.env = &g.ff->unit[u].env;
    un.rect = t.target == PipeTexTarget::kRect, un.one_d = t.target == PipeTexTarget::k1D;
    if (!un.cpp || t.depth != 1 || !t.driver_layout || t.pitch || !un.lay.init(t.fmt, t.width, t.height, t.levels)) return false;
    un.first = t.base_level < t.levels ? t.base_level : t.levels - 1;
    un.last = t.max_level < t.levels - 1 ? t.max_level : t.levels - 1;
    if (un.last < un.first) un.last = un.first;
    if (t.mem.vram + un.lay.off[t.levels] > g.d->base.vram_bytes) return false;
    un.base = reinterpret_cast<const uint8_t*>(const_cast<const uint32_t*>(g.d->base.pixels)) + t.mem.vram;
    for (int c = 0; c < 4; ++c) un.swz[c] = t.swizzle[c];
    float border[4];
    pipe::fmt_border(t.fmt, tb.samp.border, border);
    for (int c = 0; c < 4; ++c) un.border[c] = un.swz[c] < 4 ? border[un.swz[c]] : un.swz[c] == abi::kPipeSwz1 ? 1.0f : 0.0f;
    return true;
}

// ROP3 of a GL logic operation with the destination at input 0 and the source at 1 and 2 (op 0x06)
uint32_t rop3(abi::PipeLogicOp lop) {
    const uint32_t t = fixed::logic_rop(lop);
    uint32_t r = 0;
    for (uint32_t i = 0; i < 8; ++i) {
        const uint32_t dbit = i & 1u, s = i >> 1 & 1u;
        r |= (t >> (2 * s + dbit) & 1u) << i;
    }
    return r;
}

// Context state of a draw; false declines it, none: nothing shows; query: the notes alone, no register is written
// Whether the alpha after the texture environments of the units in mask comes from texels, through the arguments
// each mode reads (DOT3_RGBA: those of its colour)
bool texel_alpha(const pipe::Fixed& f, uint32_t mask) {
    bool prev = false;
    for (uint32_t u = 0; u < abi::kPipeFixedUnits; ++u) {
        if (!(mask >> u & 1u)) continue;
        const abi::PipeTexEnv& e = f.unit[u].env;
        const bool dot = e.op_rgb == static_cast<uint32_t>(PipeEnvOp::kDot3Rgba);
        const uint32_t op = dot ? e.op_rgb : e.op_a, *src = dot ? e.src_rgb : e.src_a;
        const auto o = static_cast<PipeEnvOp>(op);
        const uint32_t n = o == PipeEnvOp::kReplace ? 1u : o == PipeEnvOp::kInterpolate ? 3u : 2u;
        bool dep = false;
        for (uint32_t i = 0; i < n; ++i) {
            const auto s = static_cast<PipeEnvSrc>(src[i]);
            dep |= s == PipeEnvSrc::kPrevious ? prev : s != PipeEnvSrc::kConstant && s != PipeEnvSrc::kPrimary;
        }
        prev = dep;
    }
    return prev;
}

bool setup(Nv1Dev* d, const pipe::State& st, Draw& g, bool& none, bool query = false) {
    FbDev* self = &d->base;
    auto set = [&](GrReg r, uint32_t v) {
        if (!query) gr_set(d, r, v);
    };
    const pipe::Surface& cs = st.color[0];
    uint64_t start;
    none = false;
    if (!st.ncolor || !cs.valid()) return none = true;
    if (d->cpp != 2 || cs.fmt != PipeFmt::kB5G5R5A1Unorm) return pipe_decline(*self, "nv1: 3D only to X1R5G5B5 at depth 15", static_cast<uint32_t>(cs.fmt));
    if (!surface_at(d, cs, start)) return pipe_decline(*self, "nv1: render target layout");
    if (!canvas_of(d, start, d->base.pitch, d->cpp, cs.width, cs.height, g.c)) return pipe_decline(*self, "nv1: render target size");
    g.d = d, g.st = &st, g.ff = st.ff;
    pipe::Rect r;
    if (!fixed::clip_rect(st, cs.width, cs.height, r)) return none = true;
    const pipe::Blend& bl = st.blend[0];
    const uint32_t plane = fixed::plane_mask(cs.fmt, bl.color_mask) & 0x7fffu;
    if (!plane) return none = true;
    if (!query) target(d, g.c);
    set(kGrUxmin, g.c.x0 + r.x), set(kGrUxmax, g.c.x0 + r.x + r.w);
    set(kGrUymin, g.c.y0 + r.y), set(kGrUymax, g.c.y0 + r.y + r.h);
    g.cx0 = static_cast<float>(g.c.x0 + r.x), g.cy0 = static_cast<float>(g.c.y0 + r.y);
    g.cx1 = static_cast<float>(g.c.x0 + r.x + r.w), g.cy1 = static_cast<float>(g.c.y0 + r.y + r.h);
    g.op = kOpPlain | kOpUserClip;
    if (plane != 0x7fffu) g.op |= kOpPlaneMask, set(kGrPlane, plane);
    if (st.ds.stencil) note(self, "stencil");
    if (st.ds.depth_test && st.ds.depth_func != PipeCompare::kAlways) note(self, "depth buffer");
    if (st.rs.flags & abi::kPipeRsPolyStipple) note(self, "polygon stipple");
    if (bl.logic) {
        if (bl.logic_op == abi::PipeLogicOp::kNoop) return none = true;
        g.op = (g.op & ~0x1fu) | kOpRopSrcDst, set(kGrRop, rop3(bl.logic_op));
    } else if (bl.enable) {
        const PipeBlendFactor s = bl.src_rgb, dst = bl.dst_rgb;
        if (s == PipeBlendFactor::kZero && dst == PipeBlendFactor::kOne) return none = true;
        if (s == PipeBlendFactor::kOne && dst == PipeBlendFactor::kZero) {
        } else if (s == PipeBlendFactor::kConstAlpha && dst == PipeBlendFactor::kOneMinusConstAlpha) {
            g.blend = g.beta_const = true, g.beta = st.blend_color[3];
        } else {
            if (!(s == PipeBlendFactor::kSrcAlpha && dst == PipeBlendFactor::kOneMinusSrcAlpha)) note(self, "blend factors");
            g.blend = true;
        }
        if (bl.eq_rgb != abi::PipeBlendEq::kAdd) note(self, "blend equation");
        if (g.beta_const) {
            if (!(g.beta > 0.0f)) return none = true;
            if (g.beta < 1.0f) g.op = (g.op & ~0x1fu) | kOpBeta, set(kGrBetaReg, s1d31(g.beta));
            else g.blend = false;
        } else if (g.blend) {
            g.op = (g.op & ~0x1fu) | kOpBeta;
        }
    }
    const uint32_t mask = tnl::tex_units(st);
    g.units = mask ? 32u - static_cast<uint32_t>(__builtin_clz(mask)) : 0u;
    if (g.units > kUnits) return pipe_decline(*self, "nv1: texture units", g.units);
    for (uint32_t u = 0; u < g.units; ++u) {
        if (!(mask >> u & 1u)) continue;
        if (!init_unit(g, u)) return pipe_decline(*self, "nv1: texture layout", u);
        if (g.ff->unit[u].env.op_rgb == static_cast<uint32_t>(PipeEnvOp::kBump)) return pipe_decline(*self, "nv1: bump environment");
    }
    // the betas interpolate the shaded alpha of the control points
    if (g.blend && !g.beta_const && texel_alpha(*g.ff, mask)) note(self, "source alpha of texels");
    g.density = g.units ? kTexPx : kShadePx;
    g.fog = g.ff->fog != abi::PipeFog::kOff;
    for (int c = 0; c < 3; ++c) g.fog_color[c] = fm::clamp(g.ff->fog_color[c], 0.0f, 1.0f);
    g.sum = pipe::color_sum(*g.ff);
    g.alpha_test = g.ff->alpha_func != PipeCompare::kAlways;
    set(kGrKey, kKey);
    return true;
}

void unpack_argb(uint32_t c, float* o) {
    o[0] = gpu::sw::un8(c >> 16), o[1] = gpu::sw::un8(c >> 8), o[2] = gpu::sw::un8(c), o[3] = gpu::sw::un8(c >> 24);
}

// Painter's order of the triangles when the depth test is on: farthest first
void sort_order(Nv1Dev* d, const pipe::State& st, const tnl::Batch& b, uint32_t tris) {
    gpu::Vec<uint64_t>& o = d->order;
    if (!o.resize(tris)) return;
    const bool far_low = st.ds.depth_func == PipeCompare::kGreater || st.ds.depth_func == PipeCompare::kGreaterEqual;
    for (uint32_t i = 0; i < tris; ++i) {
        const float z = b.vertex(3 * i).z + b.vertex(3 * i + 1).z + b.vertex(3 * i + 2).z;
        const uint32_t key = static_cast<uint32_t>(fm::clamp(z * (1.0f / 3.0f), 0.0f, 1.0f) * 16777215.0f);
        o[i] = uint64_t{far_low ? key : 16777215u - key} << 32 | i; // ascending keys, stable by index
    }
    // heap sort
    auto down = [&](size_t i, size_t n) {
        for (;;) {
            size_t m = i, l = 2 * i + 1, r = l + 1;
            if (l < n && o[l] > o[m]) m = l;
            if (r < n && o[r] > o[m]) m = r;
            if (m == i) return;
            const uint64_t t = o[i];
            o[i] = o[m], o[m] = t, i = m;
        }
    };
    for (size_t i = tris / 2; i-- > 0;) down(i, tris);
    for (size_t n = tris; n > 1; --n) {
        const uint64_t t = o[0];
        o[0] = o[n - 1], o[n - 1] = t;
        down(0, n - 1);
    }
}

} // namespace

bool nv1_draw_tris(FbDev* self, const pipe::State& st, const tnl::Batch& b) {
    Nv1Dev* d = dev_of(self);
    if (d->dead) return pipe_decline(*self, "nv1: engine locked up");
    if (!st.ff) return pipe_decline(*self, "nv1: fixed function only");
    Draw g;
    bool none;
    if (!setup(d, st, g, none)) return false;
    const uint32_t tris = b.verts / 3;
    if (none || !tris) return true;
    const bool sorted = st.ds.depth_test && st.ds.depth_func != PipeCompare::kAlways && st.ds.depth_func != PipeCompare::kNever && tris > 1;
    if (sorted) sort_order(d, st, b, tris);
    const bool use_order = sorted && d->order.size() == tris;
    if (st.ds.depth_test && st.ds.depth_func == PipeCompare::kNever) return true;
    for (uint32_t i = 0; i < tris && !g.failed; ++i) {
        const uint32_t t = use_order ? static_cast<uint32_t>(d->order[i]) : i;
        PV pv[3];
        const PV* v[3];
        for (uint32_t k = 0; k < 3; ++k) {
            const tnl::Vertex& tv = b.vertex(3 * t + k);
            PV& p = pv[k];
            p.x = tv.x + static_cast<float>(g.c.x0), p.y = tv.y + static_cast<float>(g.c.y0);
            p.w = tv.rhw > 0.0f ? 1.0f / tv.rhw : 1.0f; // clip w weighs the projection
            unpack_argb(tv.argb, p.a), unpack_argb(tv.spec, p.a + 4);
            for (uint32_t u = 0; u < kUnits; ++u) {
                const float* tc = u < b.units ? b.tex(3 * t + k, u) : nullptr;
                for (uint32_t c = 0; c < 4; ++c) p.a[8 + 4 * u + c] = tc ? tc[c] : c == 3 ? 1.0f : 0.0f;
            }
            v[k] = &p;
        }
        triangle(g, v);
    }
    if (g.failed) return d->dead ? pipe_decline(*self, "nv1: engine locked up") : pipe_decline(*self, "nv1: out of memory");
    return true;
}

namespace {

uint32_t pack_5551(const float* c) { return gpu::sw::unorm(c[3], 1) << 15 | x1r5g5b5(c); }

// Colour by RECTANGLE fills inside the scissor, the colour mask as plane mask; no depth buffer
bool nv1_pipe_clear(FbDev* self, pipe::State& st, const pipe::Clear& clr) {
    Nv1Dev* d = dev_of(self);
    if (d->dead) return pipe_decline(*self, "nv1: engine locked up");
    const bool all = clr.mask & abi::kPipeClearNoMasks;
    if (const pipe::Surface& s = st.color[0]; (clr.mask & abi::kPipeClearColor) && st.ncolor && s.valid()) {
        uint64_t start;
        Canvas c;
        pipe::Rect r;
        if (d->cpp != 2 || s.fmt != PipeFmt::kB5G5R5A1Unorm || !surface_at(d, s, start) || !canvas_of(d, start, self->pitch, 2, s.width, s.height, c))
            return pipe_decline(*self, "nv1: clear target", static_cast<uint32_t>(s.fmt));
        const uint32_t mask = fixed::plane_mask(s.fmt, all ? 15u : st.blend[0].color_mask) & 0x7fffu;
        if (fixed::clip_rect(st, s.width, s.height, r) && !fill_canvas(d, c, r.x, r.y, r.w, r.h, pack_5551(clr.color), mask))
            return pipe_decline(*self, "nv1: clear");
    }
    if (clr.mask & (abi::kPipeClearDepth | abi::kPipeClearStencil)) note(self, "depth buffer");
    return true;
}

uint64_t nv1_pipe_tex_size(FbDev*, const pipe::Texture& t) {
    if (t.depth != 1 || t.samples > 1) return 0;
    if (t.fmt == PipeFmt::kZ16Unorm) // a depth buffer the engine never touches
        return t.levels == 1 && t.target == PipeTexTarget::k2D ? uint64_t{t.width} * 2u * t.height : 0;
    if (t.target != PipeTexTarget::k2D && t.target != PipeTexTarget::k1D && t.target != PipeTexTarget::kRect) return 0;
    const uint32_t max = 1u << kMaxTexLog2;
    Layout l;
    if (t.width > max || t.height > max || !l.init(t.fmt, t.width, t.height, t.levels)) return 0;
    return l.off[t.levels];
}

bool tex_rows(Nv1Dev* d, const pipe::Texture& t, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint8_t* data,
              bool write) {
    uint32_t cpp, row;
    uint64_t base;
    if (t.fmt == PipeFmt::kZ16Unorm) {
        if (level) return false;
        cpp = 2, row = t.width * 2u, base = 0;
    } else {
        Layout l;
        if (!l.init(t.fmt, t.width, t.height, t.levels) || level >= t.levels || x + w > l.w[level] || y + h > l.h[level]) return false;
        cpp = tex_bytes(t.fmt), row = l.w[level] * cpp, base = l.off[level];
    }
    const uint64_t start = t.mem.vram + base;
    if (layer || !w || !h || start + uint64_t{y + h - 1} * row + uint64_t{x + w} * cpp > d->base.vram_bytes) return false;
    if (!d->dead) (void)drain(d);
    uint8_t* vram = reinterpret_cast<uint8_t*>(const_cast<uint32_t*>(d->base.pixels)) + start;
    for (uint32_t j = 0; j < h; ++j, data += size_t{w} * cpp) {
        uint8_t* p = vram + uint64_t{y + j} * row + uint64_t{x} * cpp;
        if (write) __builtin_memcpy(p, data, size_t{w} * cpp);
        else __builtin_memcpy(data, p, size_t{w} * cpp);
    }
    return true;
}

bool nv1_pipe_tex_write(FbDev* self, const pipe::Texture& t, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                        const void* data) {
    return tex_rows(dev_of(self), t, level, layer, x, y, w, h, const_cast<uint8_t*>(static_cast<const uint8_t*>(data)), true);
}
bool nv1_pipe_tex_read(FbDev* self, const pipe::Texture& t, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                       void* data) {
    return tex_rows(dev_of(self), t, level, layer, x, y, w, h, static_cast<uint8_t*>(data), false);
}

// Copies of one format and size by IMAGE_BLIT; gpu-srv does the others
bool nv1_pipe_blit(FbDev* self, const pipe::Surface& ds, const pipe::Rect& dr, const pipe::Surface& ss, const pipe::Rect& sr, abi::PipeFilter,
                   bool mirror_x, bool mirror_y) {
    Nv1Dev* d = dev_of(self);
    uint64_t doff, soff;
    if (mirror_x || mirror_y || ds.fmt != ss.fmt || dr.w != sr.w || dr.h != sr.h) return pipe_decline(*self, "nv1: blit scaled, mirrored or converting");
    if (!surface_at(d, ds, doff) || !surface_at(d, ss, soff)) return pipe_decline(*self, "nv1: blit layout");
    if (!copy_at(d, doff, dr.x, dr.y, soff, sr.x, sr.y, sr.w, sr.h)) return pipe_decline(*self, "nv1: blit");
    return true;
}

constexpr uint32_t kEnvOps = bit(PipeEnvOp::kReplace) | bit(PipeEnvOp::kModulate) | bit(PipeEnvOp::kAdd) | bit(PipeEnvOp::kAddSigned) |
                             bit(PipeEnvOp::kInterpolate) | bit(PipeEnvOp::kSubtract) | bit(PipeEnvOp::kDot3Rgb) | bit(PipeEnvOp::kDot3Rgba);

void nv1_pipe_caps(FbDev*, abi::PipeCaps& c) {
    c.level = static_cast<uint32_t>(abi::PipeLevel::kFixed);
    c.features = abi::kPipeFeatHw | abi::kPipeFeatNpot;
    c.max_tex_size = 1u << kMaxTexLog2, c.max_fs_units = kUnits, c.max_targets = 1, c.max_attribs = pipe::kMaxAttribs;
    c.max_point_size = c.max_line_width = fm::bits(64.0f);
    c.env_ops = kEnvOps;
    c.blend_src = bit(PipeBlendFactor::kZero) | bit(PipeBlendFactor::kOne) | bit(PipeBlendFactor::kSrcAlpha) | bit(PipeBlendFactor::kConstAlpha);
    c.blend_dst = bit(PipeBlendFactor::kZero) | bit(PipeBlendFactor::kOne) | bit(PipeBlendFactor::kOneMinusSrcAlpha) |
                  bit(PipeBlendFactor::kOneMinusConstAlpha);
    c.blend_eqs = bit(abi::PipeBlendEq::kAdd);
    c.stencil_ops = 0;
    c.tex_wraps = bit(PipeWrap::kRepeat) | bit(PipeWrap::kMirroredRepeat) | bit(PipeWrap::kClampToEdge) | bit(PipeWrap::kClampToBorder) |
                  bit(PipeWrap::kMirrorClampToEdge) | bit(PipeWrap::kClamp);
    c.fixed_flags = abi::kPipeFixedLogicOp | abi::kPipeFixedColorMask | abi::kPipeFixedCrossbar;
}

uint32_t nv1_pipe_fmt_caps(FbDev* self, PipeFmt f) {
    uint32_t c = pipe::fmt_is_vertex(f) ? abi::kFmtCapVertex : 0u; // the CPU reads vertices
    if (tex_bytes(f)) c |= abi::kFmtCapFilter;
    if (f == PipeFmt::kB5G5R5A1Unorm && dev_of(self)->cpp == 2) c |= abi::kFmtCapRender | abi::kFmtCapBlend;
    return f == PipeFmt::kZ16Unorm ? c | abi::kFmtCapRender : c;
}

// FbDev::fixed_exact: the notes of setup, except closest modes of common paths (docs/gpu-3d-interface.md)
bool nv1_fixed_exact(FbDev* self, const pipe::State& st) {
    static const char* const kKept[] = {"depth buffer", nullptr};
    return fixed_exact_by_notes(*self, [&] {
        Draw g;
        bool none;
        setup(dev_of(self), st, g, none, true);
    }, kKept);
}

// FbDev::cpu_tex_view: levels in rows one after the other
bool nv1_cpu_tex_view(FbDev* self, const pipe::Texture& t, uint32_t level, pipe::TexelView& v) {
    Layout l;
    if (!t.driver_layout || t.pitch || t.depth != 1 || !l.init(t.fmt, t.width, t.height, t.levels) || level >= t.levels ||
        t.mem.vram + l.off[t.levels] > self->vram_bytes)
        return false;
    v.off = t.mem.vram + l.off[level], v.slice = l.off[t.levels], v.pitch = l.w[level] * tex_bytes(t.fmt), v.width = l.w[level], v.height = l.h[level];
    v.fmt = t.fmt;
    return true;
}

} // namespace

void init_pipe(FbDev& b) {
    b.tnl_coord_min = kCpMin + 1.0f, b.tnl_coord_max = kCpMax - 1.0f;
    b.pipe_caps = nv1_pipe_caps, b.pipe_fmt_caps = nv1_pipe_fmt_caps;
    b.pipe_tex_size = nv1_pipe_tex_size, b.pipe_tex_write = nv1_pipe_tex_write, b.pipe_tex_read = nv1_pipe_tex_read;
    b.pipe_clear = nv1_pipe_clear, b.pipe_blit = nv1_pipe_blit, b.draw_tris = nv1_draw_tris;
    b.fixed_exact = nv1_fixed_exact, b.cpu_tex_view = nv1_cpu_tex_view;
}

} // namespace fb::nv1
