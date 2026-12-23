// Cirrus Logic CL-GD5465 (Laguna3D): fixed-function triangles of the shared T&L layer, the setup the engine takes, clears
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// The engine takes triangles as the Cirrus D3D HAL (CLVMD3D) sets them up: the long edge, span widths and every attribute
// as start, step along the long edge and step per pixel (mesa-remeber lg_setup.c, docs/cl-gd5465/3D-NOTES.md). It samples
// one level of one texture, chosen here per triangle, and has neither stencil, alpha test, logic operations nor masks.

#include "drivers/cirrus-laguna/laguna.h"

#include "core/shader/fmath.h"
#include "drivers/common/fixed_util.h"

namespace fb::laguna {

namespace fm = gpu::fmath;
using abi::PipeBlendFactor;
using abi::PipeCompare;
using abi::PipeEnvOp;
using abi::PipeEnvOperand;
using abi::PipeEnvSrc;
using abi::PipeTexTarget;
using abi::PipeWrap;
using fixed::note;

namespace {

constexpr uint32_t bit(auto e) { return 1u << static_cast<uint32_t>(e); }
constexpr uint32_t kSrcFactors = bit(PipeBlendFactor::kZero) | bit(PipeBlendFactor::kOne) | bit(PipeBlendFactor::kSrcAlpha);
constexpr uint32_t kDstFactors = bit(PipeBlendFactor::kZero) | bit(PipeBlendFactor::kOne) | bit(PipeBlendFactor::kOneMinusSrcAlpha);
constexpr uint32_t kBlendOff0 = 0xdeadbeafu, kBlendOff1 = 0xbeafdeadu; // what the HAL leaves in 0x40c4/0x40c8
constexpr uint32_t kTcAlpha1 = 0x00300000;                            // 1555 alpha bit for blending
// The engine's perspective is quadratic: the vendor's LinearRatio 1.03 and MaxWRatio 1.8 left whole texels off on large
// spans, the error bound in texels picks the affine setup and the subdivision instead
constexpr double kTexelError = 1.0 / 64;
constexpr uint32_t kMaxSubdiv = 5;

bool is_primary(uint32_t s) { return s == static_cast<uint32_t>(PipeEnvSrc::kPrimary) || s == static_cast<uint32_t>(PipeEnvSrc::kPrevious); }
bool is_texture(uint32_t s) { return s == static_cast<uint32_t>(PipeEnvSrc::kTexture) || s == static_cast<uint32_t>(PipeEnvSrc::kTexture0); }

enum class Src { kPrimary, kTexture, kModulate, kOne, kOther }; // of the colour or the alpha after the texture environment

Src env_part(uint32_t op, const uint32_t* src, const uint32_t* operand, uint32_t want) {
    if (op == static_cast<uint32_t>(PipeEnvOp::kReplace) && operand[0] == want) return is_texture(src[0]) ? Src::kTexture : is_primary(src[0]) ? Src::kPrimary : Src::kOther;
    if (op == static_cast<uint32_t>(PipeEnvOp::kModulate) && operand[0] == want && operand[1] == want &&
        ((is_texture(src[0]) && is_primary(src[1])) || (is_primary(src[0]) && is_texture(src[1]))))
        return Src::kModulate;
    return Src::kOther;
}

// Where a level of a texture or a buffer of the global pitch lies: byte and line of its origin
struct Place {
    uint32_t x = 0, y = 0, w = 0, h = 0;
    TexEntry* tex = nullptr;
};

bool place_color(LgDev* d, const pipe::Surface& s, Place& p) {
    if (s.samples > 1 || s.layer || s.tiling || s.mem.vram >= d->vram) return false;
    if (s.pitch) {
        if (s.pitch != d->pitch || s.level) return false;
        p.x = static_cast<uint32_t>(s.mem.vram % d->pitch), p.y = static_cast<uint32_t>(s.mem.vram / d->pitch), p.w = s.width, p.h = s.height;
    } else {
        TexEntry* e = tex_of_surface(d, s);
        if (!e || s.level >= e->lay.levels || e->lay.kx(s.level) != 1 || e->lay.ky(s.level) != 1) return false; // scaled up levels
        p.x = e->x + e->lay.x[s.level], p.y = e->y + e->lay.y[s.level], p.w = e->lay.lw[s.level], p.h = e->lay.lh[s.level], p.tex = e;
    }
    const uint32_t cpp = pipe::fmt_info(s.fmt).bytes;
    return p.w && p.h && p.w <= kMaxCoord && p.h <= kMaxCoord && !(p.x & 63u) && p.x + p.w * cpp <= d->pitch && uint64_t{p.y + p.h} * d->pitch <= d->vram;
}

// Depth in lines of the global pitch from byte 0: a placed Z16 texture, or a depth BO of gpu-srv's heap
bool place_depth(LgDev* d, const pipe::Surface& s, uint32_t w, uint32_t h, uint32_t& y) {
    if (s.fmt != PipeFmt::kZ16Unorm || s.samples > 1 || s.layer || s.level) return false;
    if (!s.pitch && !s.driver_zs) {
        const TexEntry* e = zs_of_surface(d, s);
        if (!e) return false;
        y = e->y;
    } else {
        if (s.mem.vram % d->pitch || (!s.driver_zs && s.pitch != d->pitch)) return false;
        y = static_cast<uint32_t>(s.mem.vram / d->pitch);
    }
    return s.width >= w && s.height >= h && uint64_t{y + h} * d->pitch <= d->vram;
}

uint32_t zfunc(PipeCompare f) {
    switch (f) {
    case PipeCompare::kLess: return kZLess;
    case PipeCompare::kEqual: return kZEqual;
    case PipeCompare::kLessEqual: return kZLequal;
    case PipeCompare::kGreater: return kZGreater;
    case PipeCompare::kNotEqual: return kZNotequal;
    default: return kZGequal;
    }
}

// What a draw programs, and how its vertices become setup words
struct Ctx {
    bool none = false;
    uint32_t render = 0, flags = 0, rt_x = 0, base_y = 0, clip_x = 0, clip_y = 0, fog = 0;
    uint32_t bsrc = kBlendOff0, bdst = kBlendOff1;
    pipe::Rect clip;
    uint32_t cpp = 0;
    enum class Alpha { kNone, kVertex, kOne, kFog } alpha = Alpha::kNone; // what the alpha words carry
    TexEntry* target = nullptr;
    // texture
    bool tex = false, rect = false, persp = false;
    TexEntry* t = nullptr;
    const pipe::Sampler* samp = nullptr;
    uint32_t tc = 0, base = 0, levels = 1;
    float lw = 1, lh = 1; // of the base level, for the level of detail
    bool mip = false, varies = false;
    uint32_t npot = 0; // axes that repeat a size which is not a power of two
};

bool build(LgDev* d, const pipe::State& st, Ctx& c) {
    FbDev* self = &d->base;
    if (!st.ncolor || !st.color[0].valid()) return pipe_decline(*self, "laguna: no colour target");
    const pipe::Surface& cs = st.color[0];
    if (cs.fmt != PipeFmt::kB5G6R5Unorm && cs.fmt != PipeFmt::kB8G8R8A8Unorm) return pipe_decline(*self, "laguna: colour format", static_cast<uint32_t>(cs.fmt));
    Place p;
    if (!place_color(d, cs, p)) return pipe_decline(*self, "laguna: colour target layout");
    c.cpp = cs.fmt == PipeFmt::kB5G6R5Unorm ? 2 : 4;
    c.target = p.tex;
    const pipe::Fixed& f = *st.ff;
    if (!fixed::clip_rect(st, p.w, p.h, c.clip)) return c.none = true, true;
    c.rt_x = p.x;
    c.clip_x = kClipOn | (c.clip.x + c.clip.w - 1) << 16, c.clip_y = kClipOn | (c.clip.y + c.clip.h - 1) << 16;
    c.render = c.cpp == 2 ? kRcDepth16 : kRcDepth32;
    c.flags = kPrimGouraud;

    // Z16 only; without the test the engine neither reads nor writes Z
    uint32_t zy = 0;
    if (st.ds.depth_test && st.zs.valid() && (st.ds.depth_write || st.ds.depth_func != PipeCompare::kAlways)) {
        if (st.ds.depth_func == PipeCompare::kNever) return c.none = true, true;
        if (!place_depth(d, st.zs, p.w, p.h, zy)) {
            note(self, "depth buffer format");
            c.render |= kRcZAlways | kRcZWriteOff;
        } else {
            c.flags |= kPrimZ;
            c.render |= st.ds.depth_func == PipeCompare::kAlways ? kRcZAlways : zfunc(st.ds.depth_func) << kRcZShift;
            if (!st.ds.depth_write) c.render |= kRcZWriteOff;
        }
    } else {
        c.render |= kRcZAlways | kRcZWriteOff;
    }
    c.base_y = zy << 16 | p.y;
    if (st.ds.stencil) note(self, "stencil");
    if (st.rs.flags & abi::kPipeRsPolyStipple) note(self, "polygon stipple");
    const pipe::Blend& b = st.blend[0];
    if (b.logic && b.logic_op != abi::PipeLogicOp::kCopy) note(self, "logic operation");
    if ((b.color_mask & 7u) != 7u) {
        if (!(b.color_mask & 7u)) return c.none = true, true;
        note(self, "colour mask");
    }
    if (f.alpha_func == PipeCompare::kNever) return c.none = true, true;
    if (f.alpha_func != PipeCompare::kAlways) note(self, "alpha test");
    if (pipe::color_sum(f)) c.flags |= kPrimSpecular;

    // The texture of unit 0, its environment
    const uint32_t units = tnl::tex_units(st);
    if (units & ~1u) note(self, "texture units");
    Src rgb = Src::kPrimary, alpha = Src::kPrimary;
    if (units & 1u) {
        const abi::PipeTexEnv& e = f.unit[0].env;
        constexpr uint32_t kC = static_cast<uint32_t>(PipeEnvOperand::kColor), kA = static_cast<uint32_t>(PipeEnvOperand::kAlpha);
        rgb = env_part(e.op_rgb, e.src_rgb, e.operand_rgb, kC), alpha = env_part(e.op_a, e.src_a, e.operand_a, kA);
        if (e.shift_rgb || e.shift_a || rgb == Src::kOther) note(self, "texture environment"), rgb = rgb == Src::kOther ? Src::kModulate : rgb;
        if (alpha == Src::kOther) alpha = Src::kModulate;
    }
    const pipe::Texture* tx = units & 1u ? &st.tex[1][0].tex : nullptr;
    bool tex_alpha = false;
    if (tx) {
        const uint32_t fmt = texel_format(tx->fmt);
        tex_alpha = tx->fmt != PipeFmt::kB5G6R5Unorm && tx->fmt != PipeFmt::kB2G3R3Unorm;
        if (!tex_alpha && alpha == Src::kTexture) alpha = Src::kOne;
        if (!tex_alpha && alpha == Src::kModulate) alpha = Src::kPrimary;
        if (rgb == Src::kPrimary && b.enable && alpha != Src::kPrimary && alpha != Src::kOne)
            note(self, "texture environment"), alpha = Src::kPrimary; // the texel replaces or modulates the colour too
        if (rgb != Src::kPrimary) {
            c.t = tex_find(d, *tx);
            if (fmt == ~0u || !c.t) return pipe_decline(*self, "laguna: texture", static_cast<uint32_t>(tx->fmt));
            c.tex = true;
        }
    } else {
        alpha = Src::kPrimary;
    }

    // Blending: by the iterated or the texel alpha, or by constant factors
    const bool blend = b.enable && !(b.src_rgb == PipeBlendFactor::kOne && b.dst_rgb == PipeBlendFactor::kZero);
    bool alpha_blend = false;
    if (blend) {
        if (b.eq_rgb != abi::PipeBlendEq::kAdd) note(self, "blend equation");
        const bool s_one = b.src_rgb == PipeBlendFactor::kOne, s_zero = b.src_rgb == PipeBlendFactor::kZero;
        const bool d_one = b.dst_rgb == PipeBlendFactor::kOne, d_zero = b.dst_rgb == PipeBlendFactor::kZero;
        if (b.src_rgb == PipeBlendFactor::kSrcAlpha && b.dst_rgb == PipeBlendFactor::kOneMinusSrcAlpha) {
            alpha_blend = true;
        } else if ((s_one || s_zero) && (d_one || d_zero)) {
            c.render |= kRcBlendConst, c.flags |= kPrimBlend;
            c.bsrc = s_one ? 0xffffffu : 0u, c.bdst = d_one ? 0xffffffu : 0u;
            if (f.fog != abi::PipeFog::kOff && s_one) note(self, "fog with blending"); // one blend unit: fog or the factors
        } else {
            note(self, "blend factor");
        }
    }
    if (alpha_blend) {
        c.flags |= kPrimAlpha | kPrimBlend;
        if (alpha == Src::kTexture || alpha == Src::kModulate) {
            c.render |= kRcBlendTex;
            if (tx->fmt == PipeFmt::kB5G5R5A1Unorm) c.tc |= kTcAlpha1;
            c.alpha = alpha == Src::kModulate ? Ctx::Alpha::kVertex : Ctx::Alpha::kOne; // the vertex alpha must be 1: checked per draw
        } else {
            c.render |= kRcBlendIter, c.alpha = alpha == Src::kOne ? Ctx::Alpha::kOne : Ctx::Alpha::kVertex;
        }
        if (f.fog != abi::PipeFog::kOff) note(self, "fog with blending");
    } else if (f.fog != abi::PipeFog::kOff && !(c.render & kRcBlendMask)) {
        c.render |= kRcFog, c.flags |= kPrimAlpha, c.alpha = Ctx::Alpha::kFog;
        c.fog = fixed::unorm8(f.fog_color[0]) << 16 | fixed::unorm8(f.fog_color[1]) << 8 | fixed::unorm8(f.fog_color[2]);
    }
    if (!c.tex) return true;

    // The texture: one level per triangle, wraps of the stored size
    const pipe::Texture& t = *tx;
    const pipe::Sampler& sm = st.tex[1][0].samp;
    c.samp = &sm, c.rect = t.target == PipeTexTarget::kRect;
    c.flags |= kPrimTexture | (rgb == Src::kModulate ? kPrimModulate : 0u);
    c.base = fm::min(t.base_level, t.levels - 1);
    const uint32_t top = fm::min(t.levels - 1, fm::max(t.max_level, c.base));
    c.levels = top - c.base + 1;
    c.lw = static_cast<float>(c.t->lay.lw[c.base]), c.lh = static_cast<float>(c.t->lay.lh[c.base]);
    c.mip = sm.mip != abi::PipeMipFilter::kNone;
    if (c.mip && c.levels > 1 && sm.max_lod > 0.0f && sm.mip == abi::PipeMipFilter::kLinear) note(self, "trilinear filter");
    // the engine has no level of detail unit: a level and the filter per triangle where the clamps leave a choice
    const float thresh = sm.mag == abi::PipeFilter::kLinear && sm.min == abi::PipeFilter::kNearest && c.mip ? 0.5f : 0.0f;
    const bool level_varies = c.mip && c.levels > 1 && sm.max_lod > 0.5f && sm.min_lod < static_cast<float>(c.levels) - 0.5f;
    c.varies = level_varies || (sm.min != sm.mag && sm.max_lod > thresh && sm.min_lod <= thresh);
    if (c.varies && !(level_varies && sm.mip == abi::PipeMipFilter::kLinear)) note(self, "texture level of detail per triangle");
    c.tc |= texel_format(t.fmt) << kTcFmtShift | kTcEnable;
    for (uint32_t i = 0; i < 2; ++i) {
        const PipeWrap w = sm.wrap[i];
        const uint32_t n = i ? c.t->lay.lh[c.base] : c.t->lay.lw[c.base];
        if (i && t.target == PipeTexTarget::k1D) continue; // the replicated rows repeat
        if (w == PipeWrap::kRepeat && !c.rect) {
            if (fixed::pow2(n)) continue;
            c.npot |= 1u << i; // clamped: the same while no coordinate leaves the image
        }
        if (w == PipeWrap::kRepeat && !c.rect) {
            c.tc |= i ? kTcClampV : kTcClampU;
            continue;
        }
        c.tc |= i ? kTcClampV : kTcClampU;
        if (w == PipeWrap::kClamp && (sm.mag == abi::PipeFilter::kLinear || sm.min == abi::PipeFilter::kLinear)) note(self, "GL_CLAMP with a linear filter");
        else if (w != PipeWrap::kClampToEdge && w != PipeWrap::kClamp && w != PipeWrap::kRepeat) note(self, "texture wrap");
    }
    if (c.t->dirty_pad && !tex_repad(d, *c.t)) return pipe_decline(*self, "laguna: texture padding");
    d->tex_wait = c.levels > 1 && c.mip;
    return true;
}

// --- vertices, clipping, setup ---

struct HV {
    double x, y, z, w;             // engine coordinates (pixel centres on integers), 1/w for the texture
    double c[3], s[3], a;          // colour and specular 0..255, the alpha word's value 0..255
    double u, v;                   // texture coordinates (s/q, t/q)
};

HV lerp(const HV& p, const HV& q, double t) {
    HV o;
    o.x = p.x + (q.x - p.x) * t, o.y = p.y + (q.y - p.y) * t, o.z = p.z + (q.z - p.z) * t, o.w = p.w + (q.w - p.w) * t;
    for (int i = 0; i < 3; ++i) o.c[i] = p.c[i] + (q.c[i] - p.c[i]) * t, o.s[i] = p.s[i] + (q.s[i] - p.s[i]) * t;
    o.a = p.a + (q.a - p.a) * t;
    if (o.w > 0) o.u = (p.u * p.w + (q.u * q.w - p.u * p.w) * t) / o.w, o.v = (p.v * p.w + (q.v * q.w - p.v * p.w) * t) / o.w;
    else o.u = p.u + (q.u - p.u) * t, o.v = p.v + (q.v - p.v) * t;
    return o;
}

// One edge of the box of pixel centres: inside where sign * (coord - lim) <= 0
uint32_t clip_edge(HV* out, const HV* in, uint32_t n, int axis, double lim, double sign) {
    uint32_t m = 0;
    for (uint32_t i = 0; i < n; ++i) {
        const HV &p = in[i], &q = in[(i + 1) % n];
        const double dp = sign * ((axis ? p.y : p.x) - lim), dq = sign * ((axis ? q.y : q.x) - lim);
        if (dp <= 0) out[m++] = p;
        if ((dp <= 0) != (dq <= 0)) out[m++] = lerp(p, q, dp / (dp - dq));
    }
    return m;
}

// 16.16, wrapping modulo 2^32 as the engine's accumulators
uint32_t fix(double f) {
    double r = fm::round_even_d(f * 65536.0);
    if (!(r == r) || r > 9e15 || r < -9e15) return f > 0 ? 0x7fffffffu : 0x80000000u;
    r -= fm::floor_d(r / 4294967296.0) * 4294967296.0;
    return fm::d2u(r);
}
uint32_t ufix(double f) {
    f *= 65536.0;
    return f >= 4294967295.0 ? 0xffffffffu : f <= 0 ? 0u : fm::d2u(fm::round_even_d(f));
}

struct Plane {
    double ex1, ey1, ex2, ey2, inv, x0, y0, xs, ys, slope;
    bool right;
    void grad(double a0, double a1, double a2, double& start, double& edge, double& dx) const {
        const double d1 = a1 - a0, d2 = a2 - a0, gx = (d1 * ey2 - d2 * ey1) * inv, gy = (d2 * ex1 - d1 * ex2) * inv;
        start = a0 + (xs - x0) * gx + (ys - y0) * gy, edge = gy + slope * gx, dx = right ? -gx : gx;
    }
};

// Quadratic through the perspective correct values at the vertices and the edge midpoints (CLVMD3D 0xb00ba300)
void quad_fit(const double* px, const double* py, const double* t, const double* w, double* c) {
    static constexpr int kPair[6][2] = {{0, 0}, {1, 1}, {2, 2}, {0, 1}, {1, 2}, {0, 2}};
    double m[6][7];
    for (int i = 0; i < 6; ++i) {
        const int a = kPair[i][0], b = kPair[i][1];
        const double x = (px[a] + px[b]) * 0.5 - px[0], y = (py[a] + py[b]) * 0.5 - py[0];
        m[i][0] = 1, m[i][1] = x, m[i][2] = y, m[i][3] = x * x, m[i][4] = x * y, m[i][5] = y * y;
        m[i][6] = (t[a] * w[a] + t[b] * w[b]) / (w[a] + w[b]);
    }
    for (int i = 0; i < 6; ++i) {
        int piv = i;
        for (int j = i + 1; j < 6; ++j)
            if ((m[j][i] < 0 ? -m[j][i] : m[j][i]) > (m[piv][i] < 0 ? -m[piv][i] : m[piv][i])) piv = j;
        for (int k = 0; k < 7; ++k) {
            const double tmp = m[i][k];
            m[i][k] = m[piv][k], m[piv][k] = tmp;
        }
        if (m[i][i] == 0) {
            for (int k = 0; k < 6; ++k) c[k] = k ? 0 : t[0];
            return;
        }
        for (int j = i + 1; j < 6; ++j) {
            const double r = m[j][i] / m[i][i];
            for (int k = i; k < 7; ++k) m[j][k] -= r * m[i][k];
        }
    }
    for (int i = 5; i >= 0; --i) {
        double s = m[i][6];
        for (int k = i + 1; k < 6; ++k) s -= m[i][k] * c[k];
        c[i] = s / m[i][i];
    }
}

uint32_t word_count(uint32_t f) {
    const uint32_t alpha = f & kPrimAlpha ? 1u : 0u;
    return 11 + (f & kPrimGouraud ? 6u : 0u) + (f & kPrimZ ? 3u : 0u) + (f & kPrimTexture ? (f & kPrimPersp ? 12u : 6u) : 0u) + 3 * alpha +
           (f & kPrimSpecular ? 9 + alpha : 0u);
}

// The setup words of a triangle after the header (lg_setup_triangle), 0 when it covers no row
uint32_t setup(uint32_t f, const HV* const* in, double su, double sv, uint32_t* out) {
    const HV* v[3] = {in[0], in[1], in[2]};
    // top, middle, bottom; of two on the top row the left one starts the long edge, of two on the bottom the left one ends it
    for (int i = 0; i < 2; ++i)
        for (int j = 0; j < 2 - i; ++j)
            if (v[j]->y > v[j + 1]->y || (v[j]->y == v[j + 1]->y && v[j]->x > v[j + 1]->x)) {
                const HV* t = v[j];
                v[j] = v[j + 1], v[j + 1] = t;
            }
    if (v[1]->y == v[2]->y && v[1]->x < v[2]->x) {
        const HV* t = v[1];
        v[1] = v[2], v[2] = t;
    }
    double px[3], py[3], yc[3];
    for (int i = 0; i < 3; ++i) px[i] = v[i]->x, py[i] = v[i]->y, yc[i] = fm::ceil_d(py[i]);
    const double total = yc[2] - yc[0];
    if (total <= 0 || py[2] == py[0]) return 0;
    Plane p;
    p.x0 = px[0], p.y0 = py[0], p.ex1 = px[1] - px[0], p.ey1 = py[1] - py[0], p.ex2 = px[2] - px[0], p.ey2 = py[2] - py[0];
    const double det = p.ex1 * p.ey2 - p.ex2 * p.ey1;
    if (det == 0) return 0;
    p.inv = 1 / det, p.slope = p.ex2 / p.ey2, p.ys = yc[0], p.xs = px[0] + (p.ys - py[0]) * p.slope;
    const double sl_up = py[1] > py[0] ? p.ex1 / p.ey1 : 0, sl_lo = py[2] > py[1] ? (px[2] - px[1]) / (py[2] - py[1]) : 0;
    int32_t upper = fm::d2i(yc[1] - yc[0]) - 1, lower = fm::d2i(yc[2] - yc[1]);
    p.right = px[1] < px[0] + p.ey1 * p.slope; // the middle vertex left of the long edge: spans run leftwards
    double w0, wm, dw_up, dw_lo;
    if (upper < 0) {
        const double xe = px[1] + (p.ys - py[1]) * sl_lo;
        w0 = (p.right ? p.xs - xe : xe - p.xs) + 1, wm = w0, dw_up = p.right ? p.slope - sl_lo : sl_lo - p.slope, dw_lo = 0;
        upper = fm::d2i(total) - 1, lower = 0;
    } else {
        const double xe = px[0] + (p.ys - py[0]) * sl_up;
        w0 = (p.right ? p.xs - xe : xe - p.xs) + 1, dw_up = p.right ? p.slope - sl_up : sl_up - p.slope;
        if (lower > 0) {
            const double xl = px[0] + (yc[1] - py[0]) * p.slope, xm = px[1] + (yc[1] - py[1]) * sl_lo;
            wm = (p.right ? xl - xm : xm - xl) + 1, dw_lo = p.right ? p.slope - sl_lo : sl_lo - p.slope;
        } else {
            wm = 1, dw_lo = 0, upper = fm::d2i(total) - 1;
        }
    }
    uint32_t* w = out;
    w[kTwX] = ((fix(p.xs) + kXBias) & 0x0fffffffu) | kXFlags | (p.right ? kXRight : 0u);
    w[kTwY] = static_cast<uint32_t>(fm::d2i(p.ys)) << 16;
    w[kTwSlope] = fix(p.slope);
    w[kTwRows] = static_cast<uint32_t>(lower) << 16 | static_cast<uint32_t>(upper);
    w[kTwW0] = fix(w0), w[kTwWm] = fix(wm), w[kTwDwUp] = fix(dw_up), w[kTwDwLo] = fix(dw_lo);
    auto rgb = [&](bool spec, uint32_t* o, bool split) { // starts, edge steps, pixel steps interleaved
        for (int i = 0; i < 3; ++i) {
            double s, e, dx;
            const double* a[3] = {spec ? v[0]->s : v[0]->c, spec ? v[1]->s : v[1]->c, spec ? v[2]->s : v[2]->c};
            p.grad(a[0][i], a[1][i], a[2][i], s, e, dx);
            if (split) o[kTwR + i] = fix(s), o[kTwMain + i] = fix(e), o[kTwMain + 3 + i] = fix(dx);
            else o[i] = fix(s), o[3 + i] = fix(e), o[6 + i] = fix(dx);
        }
    };
    if (f & kPrimGouraud) {
        rgb(false, w, true);
        w += kTwMain + 6;
    } else {
        for (int i = 0; i < 3; ++i) w[kTwR + i] = fix(in[2]->c[i]);
        w += kTwMain;
    }
    if (f & kPrimZ) {
        double s, e, dx;
        p.grad(v[0]->z, v[1]->z, v[2]->z, s, e, dx);
        w[0] = ufix(s * 65536.0), w[1] = fix(e * 65536.0), w[2] = fix(dx * 65536.0);
        w += 3;
    }
    if (f & kPrimTexture) {
        double tu[3], tv[3], rhw[3];
        for (int i = 0; i < 3; ++i) tu[i] = v[i]->u * su, tv[i] = v[i]->v * sv, rhw[i] = v[i]->w;
        if (f & kPrimPersp) {
            const double s = p.slope, x = p.xs - px[0], y = p.ys - py[0];
            double c[2][6];
            quad_fit(px, py, tv, rhw, c[0]), quad_fit(px, py, tu, rhw, c[1]);
            for (int i = 0; i < 2; ++i) {
                const double* k = c[i];
                const double gx = k[1] + k[3] * (2 * x + 1) + k[4] * y;
                const double fv = k[0] + k[1] * x + k[2] * y + k[3] * x * x + k[4] * x * y + k[5] * y * y;
                const double fe = k[1] * s + k[2] + k[3] * (2 * x * s + s * s) + k[4] * (x + s * y + s) + k[5] * (2 * y + 1);
                const double ddx = 2 * k[3], dde = 2 * (k[3] * s * s + k[4] * s + k[5]), dxe = (2 * k[3] * s + k[4]) * (p.right ? -1 : 1);
                const double fx = p.right ? -(gx - 2 * k[3]) : gx;
                w[i] = fix(fv), w[2 + i] = fix(fe), w[4 + i] = fix(fx), w[6 + i] = fix(dde * 256), w[8 + i] = fix(ddx * 256), w[10 + i] = fix(dxe * 256);
            }
            w += 12;
        } else {
            double s[2], e[2], dx[2];
            p.grad(tv[0], tv[1], tv[2], s[0], e[0], dx[0]), p.grad(tu[0], tu[1], tu[2], s[1], e[1], dx[1]);
            w[0] = fix(s[0]), w[1] = fix(s[1]), w[2] = fix(e[0]), w[3] = fix(e[1]), w[4] = fix(dx[0]), w[5] = fix(dx[1]);
            w += 6;
        }
    }
    if (f & kPrimAlpha) { // 1..256: biased by one
        double s, e, dx;
        p.grad(v[0]->a, v[1]->a, v[2]->a, s, e, dx);
        s += 1;
        if (s >= 256) s = 255.99998;
        w[0] = fix(s), w[1] = fix(e), w[2] = fix(dx);
        w += 3;
    }
    if (f & kPrimSpecular) {
        if (f & kPrimAlpha) *w++ = 0;
        if (f & kPrimGouraud) {
            rgb(true, w, false);
        } else {
            for (int i = 0; i < 3; ++i) w[i] = fix(in[2]->s[i]);
            for (int i = 3; i < 9; ++i) w[i] = 0;
        }
        w += 9;
    }
    return static_cast<uint32_t>(w - out);
}

struct Draw {
    LgDev* d;
    const Ctx& c;
    double xmin, xmax, ymin, ymax;
    uint32_t flags; // of the current texture level
    double su = 1, sv = 1;
};

bool emit(Draw& dr, const HV& a, const HV& b, const HV& cc, uint32_t flags) {
    uint32_t w[64];
    const HV* v[3] = {&a, &b, &cc};
    const uint32_t n = setup(flags, v, dr.su, dr.sv, w + 1);
    if (!n) return true;
    if (n != word_count(flags)) return false;
    w[0] = kPrimTriangle | flags | n;
    ++dr.d->prims;
    return port_packet(dr.d, w, n + 1);
}

// Perspective of the texture: affine where 1/w hardly changes, the quadratic up to a ratio, subdivided beyond
bool textured(Draw& dr, const HV& a, const HV& b, const HV& c, uint32_t depth) {
    const double wmin = fm::min(a.w, fm::min(b.w, c.w)), wmax = fm::max(a.w, fm::max(b.w, c.w));
    uint32_t f = dr.flags & ~kPrimPersp;
    if (!(wmin > 0)) return emit(dr, a, b, c, f);
    // texels the triangle spans; affine error about r/4, the quadratic one about r^3/25 of that
    const double r = wmax / wmin - 1, span = fm::max((fm::max(a.u, fm::max(b.u, c.u)) - fm::min(a.u, fm::min(b.u, c.u))) * dr.su,
                                                     (fm::max(a.v, fm::max(b.v, c.v)) - fm::min(a.v, fm::min(b.v, c.v))) * dr.sv);
    if (r * span <= 4 * kTexelError) return emit(dr, a, b, c, f);
    if (r * r * r * span > 25 * kTexelError && depth < kMaxSubdiv) {
        auto mid = [](const HV& p, const HV& q) { return lerp(p, q, 0.5); };
        const HV ab = mid(a, b), bc = mid(b, c), ca = mid(c, a);
        return textured(dr, a, ab, ca, depth + 1) && textured(dr, ab, b, bc, depth + 1) && textured(dr, ca, bc, c, depth + 1) &&
               textured(dr, ab, bc, ca, depth + 1);
    }
    return emit(dr, a, b, c, f | kPrimPersp);
}

// Inside the box of pixel centres of the scissor as it is, else cut by it into a fan
bool triangle(Draw& dr, const HV& a, const HV& b, const HV& c) {
    const bool tex = dr.flags & kPrimTexture;
    auto one = [&](const HV& p, const HV& q, const HV& r) { return tex ? textured(dr, p, q, r, 0) : emit(dr, p, q, r, dr.flags); };
    if (fm::min(a.x, fm::min(b.x, c.x)) >= dr.xmin && fm::max(a.x, fm::max(b.x, c.x)) <= dr.xmax && fm::min(a.y, fm::min(b.y, c.y)) >= dr.ymin &&
        fm::max(a.y, fm::max(b.y, c.y)) <= dr.ymax)
        return one(a, b, c);
    HV p[2][9] = {{a, b, c}};
    uint32_t m = clip_edge(p[1], p[0], 3, 0, dr.xmin, -1);
    m = clip_edge(p[0], p[1], m, 0, dr.xmax, 1);
    m = clip_edge(p[1], p[0], m, 1, dr.ymin, -1);
    m = clip_edge(p[0], p[1], m, 1, dr.ymax, 1);
    for (uint32_t i = 2; i < m; ++i)
        if (!one(p[0][0], p[0][i - 1], p[0][i])) return false;
    return true;
}

// GL's lambda at the centroid (lg_tri_lambda), u and v in texels of the base level
bool lambda_of(const HV* v, float lw, float lh, bool rect, float& lambda) {
    const double x1 = v[1].x - v[0].x, y1 = v[1].y - v[0].y, x2 = v[2].x - v[0].x, y2 = v[2].y - v[0].y, area = x1 * y2 - x2 * y1;
    const double q0 = v[0].w, q1 = v[1].w, q2 = v[2].w, qc = (q0 + q1 + q2) / 3;
    if (area == 0 || !(qc > 0)) return false;
    const double sw = rect ? 1 : lw, sh = rect ? 1 : lh;
    const double u0 = v[0].u * q0 * sw, u1 = v[1].u * q1 * sw, u2 = v[2].u * q2 * sw, t0 = v[0].v * q0 * sh, t1 = v[1].v * q1 * sh, t2 = v[2].v * q2 * sh;
    const double uc = (u0 + u1 + u2) / 3 / qc, tc = (t0 + t1 + t2) / 3 / qc, ia = 1 / area;
    const double dqdx = ((q1 - q0) * y2 - (q2 - q0) * y1) * ia, dqdy = ((q2 - q0) * x1 - (q1 - q0) * x2) * ia;
    const double dudx = (((u1 - u0) * y2 - (u2 - u0) * y1) * ia - uc * dqdx) / qc, dudy = (((u2 - u0) * x1 - (u1 - u0) * x2) * ia - uc * dqdy) / qc;
    const double dtdx = (((t1 - t0) * y2 - (t2 - t0) * y1) * ia - tc * dqdx) / qc, dtdy = (((t2 - t0) * x1 - (t1 - t0) * x2) * ia - tc * dqdy) / qc;
    const double rho2 = fm::max(dudx * dudx + dtdx * dtdx, dudy * dudy + dtdy * dtdy);
    lambda = rho2 > 0 ? 0.5f * fm::log2(static_cast<float>(rho2)) : -1e30f;
    return true;
}

// The level and filter of a triangle's level of detail (GL 1.2 3.8.5-3.8.8); LINEAR_MIPMAP_* take the nearest level
bool bind_level(Draw& dr, float lambda) {
    LgDev* d = dr.d;
    const Ctx& c = dr.c;
    const pipe::Sampler& sm = *c.samp;
    lambda = fm::clamp(lambda + sm.lod_bias, sm.min_lod, sm.max_lod);
    const float thresh = sm.mag == abi::PipeFilter::kLinear && sm.min == abi::PipeFilter::kNearest && c.mip ? 0.5f : 0.0f;
    abi::PipeFilter filter = sm.mag;
    uint32_t i = 0;
    if (lambda > thresh) {
        filter = sm.min;
        if (c.mip && lambda > 0.5f) {
            const float n = static_cast<float>(c.levels);
            i = lambda < n - 0.5f ? static_cast<uint32_t>(fm::ceil(lambda + 0.5f)) - 1 : c.levels - 1;
        }
    }
    const TexLayout& t = c.t->lay;
    const uint32_t l = c.base + i;
    dr.su = (c.rect ? 1.0 : t.lw[l]) * t.kx(l), dr.sv = (c.rect ? 1.0 : t.lh[l]) * t.ky(l);
    const uint32_t tc = c.tc | (fixed::log2_floor(t.sw[l]) - kMinTexLog2) << kTcWShift | (fixed::log2_floor(t.sh[l]) - kMinTexLog2) << kTcHShift |
                        (filter == abi::PipeFilter::kLinear ? kTcBilinear : 0u);
    if (filter == abi::PipeFilter::kLinear && ((t.kx(l) > 1 && t.lw[l] > 1) || (t.ky(l) > 1 && t.lh[l] > 1)))
        note(&d->base, "bilinear filter of a level below 16 texels"); // scaled up: the filter sees its texels repeated
    const uint32_t x = c.t->x + t.x[l], y = c.t->y + t.y[l];
    return port_reg(d, kTexCtl, tc) && port_reg(d, kTexBase, (y >> 4) << 20 | (x & 0x1fe0u)) &&
           port_reg(d, kKeyHigh, filter == abi::PipeFilter::kLinear ? kKeyBilinear : 0u);
}

bool context(LgDev* d, const Ctx& c) {
    static constexpr uint32_t kZero[] = {k3d4100, 0x4108, 0x410c, 0x4110, kKeyLow, 0x4134, 0x4138, kClipMin};
    for (const uint32_t r : kZero)
        if (!port_reg(d, r, 0)) return false;
    return port_reg(d, kWidthStart, 0x10000) && port_reg(d, kRender, c.render) && port_reg(d, kRtX, c.rt_x) && port_reg(d, kBaseY, c.base_y) &&
           port_reg(d, kClipX, c.clip_x) && port_reg(d, kClipY, c.clip_y) && port_reg(d, kFogColor, c.fog) && port_reg(d, kBlendSrc, c.bsrc) &&
           port_reg(d, kBlendDst, c.bdst) && (c.tex || port_reg(d, kTexCtl, 0));
}

double byte(uint32_t argb, int shift) { return static_cast<double>(argb >> shift & 255u); }

} // namespace

bool lg_draw_tris(FbDev* self, const pipe::State& st, const tnl::Batch& b) {
    LgDev* d = dev_of(self);
    if (d->dead) return pipe_decline(*self, "laguna: engine locked up");
    Ctx c;
    if (!build(d, st, c)) return false;
    if (c.none || b.verts < 3) return true;
    if (!use_3d(d) || !context(d, c)) return pipe_decline(*self, "laguna: engine");
    Draw dr{d, c, c.clip.x - 0.5, c.clip.x + c.clip.w - 0.5, c.clip.y - 0.5, c.clip.y + c.clip.h - 0.5, c.flags};
    if (c.tex && !c.varies && !bind_level(dr, 0.0f)) return pipe_decline(*self, "laguna: engine");
    bool vertex_alpha_note = false, npot_note = false;
    for (uint32_t i = 0; i + 3 <= b.verts; i += 3) {
        HV v[3];
        bool flat = true;
        for (uint32_t k = 0; k < 3; ++k) {
            const tnl::Vertex& t = b.vertex(i + k);
            HV& o = v[k];
            o.x = t.x - 0.5, o.y = t.y - 0.5, o.z = fm::clamp(t.z, 0.0f, 1.0f), o.w = t.rhw, o.u = o.v = 0;
            for (int j = 0; j < 3; ++j) o.c[j] = byte(t.argb, 16 - 8 * j), o.s[j] = byte(t.spec, 16 - 8 * j);
            o.a = c.alpha == Ctx::Alpha::kFog ? byte(t.spec, 24) : c.alpha == Ctx::Alpha::kOne ? 255.0 : byte(t.argb, 24);
            if (c.alpha == Ctx::Alpha::kVertex && (c.render & kRcBlendMask) == kRcBlendTex && (t.argb >> 24) != 255u) vertex_alpha_note = true;
            if (c.tex) {
                const float* tc = b.tex(i + k, 0);
                const float q = tc[3] != 0.0f ? tc[3] : 1.0f;
                o.u = tc[0] / q, o.v = tc[1] / q, o.w = t.rhw * q;
            }
            if (!(o.w > 0)) o.w = 1.0 / 65536.0;
            flat = flat && t.argb == b.vertex(i).argb && t.spec == b.vertex(i).spec;
        }
        dr.flags = c.flags & ~(flat ? kPrimGouraud : 0u);
        if (c.tex && c.varies) {
            float lambda;
            if (!lambda_of(v, c.lw, c.lh, c.rect, lambda)) continue;
            if (!bind_level(dr, lambda)) return pipe_decline(*self, "laguna: engine");
        }
        if (c.npot) {
            const bool linear = c.samp->mag == abi::PipeFilter::kLinear || c.samp->min == abi::PipeFilter::kLinear;
            for (int k = 0; k < 2; ++k)
                for (const HV& o : v)
                    if ((c.npot >> k & 1) && (linear || (k ? o.v : o.u) < 0 || (k ? o.v : o.u) > 1)) npot_note = true;
        }
        if (c.tex && !c.rect) { // whole periods of repeating coordinates off, for the range of the accumulators
            for (int k = 0; k < 2; ++k) {
                const bool clamp = c.tc & (k ? kTcClampV : kTcClampU);
                double lo = 1e300;
                for (const HV& o : v) lo = fm::min(lo, k ? o.v : o.u);
                const double shift = clamp ? 0.0 : fm::floor_d(lo);
                for (HV& o : v) (k ? o.v : o.u) -= shift;
            }
        }
        ++d->triangles;
        if (!triangle(dr, v[0], v[1], v[2])) return pipe_decline(*self, "laguna: engine");
    }
    if (vertex_alpha_note) note(self, "blend by the product of texel and vertex alpha");
    if (npot_note) note(self, "repeat of a texture that is not a power of two");
    if (c.target && c.target->lay.lw[st.color[0].level] != c.target->lay.sw[st.color[0].level]) c.target->dirty_pad = true;
    if (c.target && c.target->lay.lh[st.color[0].level] != c.target->lay.sh[st.color[0].level]) c.target->dirty_pad = true;
    return true;
}

namespace {

uint32_t pack(PipeFmt f, const float* c) {
    auto field = [](float v, uint32_t max) { return static_cast<uint32_t>(fm::iround(fm::clamp(v, 0.0f, 1.0f) * static_cast<float>(max))); };
    return f == PipeFmt::kB5G6R5Unorm ? field(c[0], 31) << 11 | field(c[1], 63) << 5 | field(c[2], 31) : fixed::pack_constant(c);
}

// Colour and depth by fills of the BitBLT engine inside the scissor, the colour mask as its plane mask
bool lg_pipe_clear(FbDev* self, pipe::State& st, const pipe::Clear& clr) {
    LgDev* d = dev_of(self);
    if (d->dead) return pipe_decline(*self, "laguna: engine locked up");
    const bool all = clr.mask & abi::kPipeClearNoMasks;
    pipe::Rect r;
    if (const pipe::Surface& s = st.color[0]; (clr.mask & abi::kPipeClearColor) && st.ncolor && s.valid()) {
        Place p;
        if ((s.fmt != PipeFmt::kB5G6R5Unorm && s.fmt != PipeFmt::kB8G8R8A8Unorm) || !place_color(d, s, p)) return pipe_decline(*self, "laguna: clear target");
        const uint32_t cpp = s.fmt == PipeFmt::kB5G6R5Unorm ? 2 : 4, mask = fixed::plane_mask(s.fmt, all ? 15u : st.blend[0].color_mask);
        if (fixed::clip_rect(st, p.w, p.h, r) &&
            !fill_2d(d, {uint64_t{p.y} * d->pitch + p.x, d->pitch, cpp}, r.x, r.y, r.w, r.h, pack(s.fmt, clr.color), cpp == 2 ? mask & 0xffffu : mask))
            return pipe_decline(*self, "laguna: clear");
        if (p.tex) p.tex->dirty_pad = true;
    }
    if (const pipe::Surface& s = st.zs; (clr.mask & abi::kPipeClearDepth) && s.valid() && (all || st.ds.depth_write)) {
        uint32_t y;
        if (!place_depth(d, s, s.width, s.height, y)) return pipe_decline(*self, "laguna: clear depth target");
        const uint32_t z = fm::d2u(static_cast<double>(fm::clamp(clr.depth, 0.0f, 1.0f)) * 65535.0 + 0.5);
        if (fixed::clip_rect(st, s.width, s.height, r) && !fill_2d(d, {uint64_t{y} * d->pitch, d->pitch, 2}, r.x, r.y, r.w, r.h, z, ~0u))
            return pipe_decline(*self, "laguna: clear depth");
    }
    return true;
}

// Copies of one format and size by the BitBLT engine; gpu-srv does the others
bool lg_pipe_blit(FbDev* self, const pipe::Surface& ds, const pipe::Rect& dr, const pipe::Surface& ss, const pipe::Rect& sr, abi::PipeFilter, bool mx, bool my) {
    LgDev* d = dev_of(self);
    if (mx || my || ds.fmt != ss.fmt || dr.w != sr.w || dr.h != sr.h) return pipe_decline(*self, "blit: scaled, mirrored or converting");
    Place pd, ps;
    if (!place_color(d, ds, pd) || !place_color(d, ss, ps)) return pipe_decline(*self, "blit: layout");
    const uint32_t cpp = pipe::fmt_info(ds.fmt).bytes;
    if (dr.x + dr.w > pd.w || dr.y + dr.h > pd.h || sr.x + sr.w > ps.w || sr.y + sr.h > ps.h ||
        !copy_rect(d, pd.x + dr.x * cpp, pd.y + dr.y, ps.x + sr.x * cpp, ps.y + sr.y, sr.w * cpp, sr.h))
        return pipe_decline(*self, "blit: BitBLT engine");
    if (pd.tex) pd.tex->dirty_pad = true;
    return true;
}

void lg_pipe_caps(FbDev*, abi::PipeCaps& c) {
    c.level = static_cast<uint32_t>(abi::PipeLevel::kFixed);
    c.features = abi::kPipeFeatHw;
    c.max_tex_size = 1u << kMaxTexLog2, c.max_fs_units = 1, c.max_targets = 1, c.max_attribs = pipe::kMaxAttribs;
    c.max_point_size = c.max_line_width = fm::bits(64.0f);
    c.env_ops = bit(PipeEnvOp::kReplace) | bit(PipeEnvOp::kModulate);
    c.blend_src = kSrcFactors, c.blend_dst = kDstFactors;
    c.blend_eqs = bit(abi::PipeBlendEq::kAdd);
    c.stencil_ops = 0;
    c.tex_wraps = bit(PipeWrap::kRepeat) | bit(PipeWrap::kClampToEdge) | bit(PipeWrap::kClamp);
    c.fixed_flags = 0;
}

uint32_t lg_pipe_fmt_caps(FbDev*, PipeFmt f) {
    uint32_t c = pipe::fmt_is_vertex(f) ? abi::kFmtCapVertex : 0u;
    if (texel_format(f) != ~0u) c |= abi::kFmtCapFilter | (pipe::fmt_texture_by_caps(f) ? abi::kFmtCapTexture : 0u);
    if (f == PipeFmt::kB5G6R5Unorm || f == PipeFmt::kB8G8R8A8Unorm) c |= abi::kFmtCapRender | abi::kFmtCapBlend;
    return f == PipeFmt::kZ16Unorm ? c | abi::kFmtCapRender : c;
}

} // namespace

void init_pipe(FbDev& b) {
    b.pipe_caps = lg_pipe_caps, b.pipe_fmt_caps = lg_pipe_fmt_caps;
    b.pipe_clear = lg_pipe_clear, b.pipe_blit = lg_pipe_blit, b.draw_tris = lg_draw_tris;
}

} // namespace fb::laguna
