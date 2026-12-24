// NVIDIA RIVA 128 / 128ZX (NV03): fixed-function triangles of the shared T&L layer on the D3D triangle (class 0x48, hw
// 0x57) as the vendor's driver programs it, square Morton textures of 16 bit texels, clears and copies
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/nv-riva/riva_nv3.h"

#include "core/fixed.h"
#include "core/shader/fmath.h"
#include "drivers/common/fixed_util.h"
#include "core/util/sw_tex.h"

namespace fb::riva::nv3 {

namespace fm = gpu::fmath;
using abi::PipeBlendFactor;
using abi::PipeCompare;
using abi::PipeEnvOp;
using abi::PipeEnvOperand;
using abi::PipeEnvSrc;
using abi::PipeFilter;
using abi::PipeTexTarget;
using abi::PipeWrap;
using fixed::note;

namespace {

constexpr uint32_t bit(auto e) { return 1u << static_cast<uint32_t>(e); }
constexpr float kCoordRange = 2048.0f; // the guard band of the vendor's D3D driver
constexpr uint32_t kMaxLog2 = 10, kLevels = kMaxLog2 + 1, kMaxCoord = 2047;

struct TexFmt {
    uint32_t hw = 0;
    bool alpha = false;
};
bool tex_fmt(PipeFmt f, TexFmt& o) {
    switch (f) {
    case PipeFmt::kB5G5R5A1Unorm: o = {kTfA1R5G5B5, true}; return true;
    case PipeFmt::kB4G4R4A4Unorm: o = {kTfA4R4G4B4, true}; return true;
    case PipeFmt::kB5G6R5Unorm: o = {kTfR5G6B5, false}; return true;
    default: return false;
    }
}
uint32_t dim(uint32_t v, uint32_t l) { return v >> l ? v >> l : 1u; }

// Each level a square of its longer side and at least 4x4, the texels of the shorter side repeated, 256 byte aligned
struct Layout {
    uint32_t levels = 0, bytes = 0, off[kLevels] = {}, log2[kLevels] = {};
    bool init(const pipe::Texture& t) {
        const uint32_t big = fm::max(t.width, t.height);
        if (!t.width || !t.height || !fixed::pow2(t.width) || !fixed::pow2(t.height) || big > 1u << kMaxLog2 || !t.levels ||
            t.levels > fixed::log2_floor(big) + 1)
            return false;
        uint32_t at = 0;
        for (uint32_t l = 0; l < t.levels; ++l) {
            log2[l] = fm::max(fixed::log2_floor(fm::max(dim(t.width, l), dim(t.height, l))), kTexMinLog2);
            off[l] = at, at += fixed::align_to(2u << 2 * log2[l], kTexAlign);
        }
        levels = t.levels, bytes = at;
        return true;
    }
};
uint32_t morton(uint32_t x, uint32_t y) {
    uint32_t m = 0;
    for (uint32_t i = 0; i < kMaxLog2; ++i) m |= (x >> i & 1u) << 2 * i | (y >> i & 1u) << (2 * i + 1);
    return m;
}

bool linear_of(const pipe::Surface& s, uint32_t& off, uint32_t& pitch) {
    if (!s.valid() || s.tiling || s.samples > 1 || s.layer || s.level || !s.pitch || s.driver_zs || s.mem.vram > UINT32_MAX) return false;
    off = static_cast<uint32_t>(s.mem.vram), pitch = s.pitch;
    return !(off & 15u) && !(pitch & 15u) && pitch <= kMaxPitch && s.width <= kMaxCoord && s.height <= kMaxCoord;
}

// The engine modulates texel and vertex colour: an environment is the vertex colour it takes, primary or white
struct Env {
    bool rgb_white = false, a_white = false;
};
bool env_of(const abi::PipeTexEnv& e, bool tex_alpha, Env& o) {
    if (e.shift_rgb || e.shift_a) return false;
    enum Arg { kOther, kTex, kPrim };
    auto arg = [](uint32_t s, uint32_t operand, PipeEnvOperand want) {
        if (operand != static_cast<uint32_t>(want)) return kOther;
        const auto src = static_cast<PipeEnvSrc>(s);
        return src == PipeEnvSrc::kTexture || s == static_cast<uint32_t>(PipeEnvSrc::kTexture0) ? kTex
               : src == PipeEnvSrc::kPrimary || src == PipeEnvSrc::kPrevious                  ? kPrim
                                                                                                : kOther;
    };
    auto rgb = [&](int i) { return arg(e.src_rgb[i], e.operand_rgb[i], PipeEnvOperand::kColor); };
    auto alpha = [&](int i) { return arg(e.src_a[i], e.operand_a[i], PipeEnvOperand::kAlpha); };
    auto pair = [](Arg a, Arg b) { return (a == kTex && b == kPrim) || (a == kPrim && b == kTex); };
    switch (static_cast<PipeEnvOp>(e.op_rgb)) {
    case PipeEnvOp::kReplace:
        if (rgb(0) != kTex) return false;
        o.rgb_white = true;
        break;
    case PipeEnvOp::kModulate:
        if (!pair(rgb(0), rgb(1))) return false;
        break;
    case PipeEnvOp::kInterpolate: // GL_DECAL of a texture without alpha
        if (tex_alpha || rgb(0) != kTex || rgb(1) != kPrim || arg(e.src_rgb[2], e.operand_rgb[2], PipeEnvOperand::kAlpha) != kTex) return false;
        o.rgb_white = true;
        break;
    default: return false;
    }
    switch (static_cast<PipeEnvOp>(e.op_a)) {
    case PipeEnvOp::kReplace:
        if (alpha(0) == kTex) o.a_white = true;
        else if (alpha(0) != kPrim || tex_alpha) return false;
        break;
    case PipeEnvOp::kModulate:
        if (!pair(alpha(0), alpha(1))) return false;
        break;
    default: return false;
    }
    return true;
}

// Blending words of the vendor's table whose meaning is known: alpha source [11:10] (source alpha, its inverse or one),
// no source [31], no destination [30], add [28]; the two pass ones blend the destination first and add the source.
// keep: (ZERO, ONE) draws no colour.
bool blend_of(PipeBlendFactor s, PipeBlendFactor d, uint32_t& word, uint32_t& pass2, bool& keep) {
    using F = PipeBlendFactor;
    pass2 = 0, keep = false, word = kCtlBlendOff;
    struct Row {
        F s, d;
        uint32_t word, pass2;
    };
    static constexpr Row kRows[] = {
        {F::kOne, F::kZero, kCtlBlendOff, 0},
        {F::kSrcAlpha, F::kOneMinusSrcAlpha, 0x00000100, 0},
        {F::kOneMinusSrcAlpha, F::kSrcAlpha, 0x00000900, 0},
        {F::kSrcAlpha, F::kZero, 0x40000100, 0},
        {F::kOneMinusSrcAlpha, F::kZero, 0x40000900, 0},
        {F::kZero, F::kSrcAlpha, 0x80000900, 0},
        {F::kZero, F::kOneMinusSrcAlpha, 0x80000100, 0},
        {F::kZero, F::kZero, 0xc0000100, 0},
        {F::kOne, F::kOne, 0x10000000, 0},
        {F::kOne, F::kOneMinusSrcAlpha, 0x80000100, 0x10000000},
        {F::kOne, F::kSrcAlpha, 0x80000900, 0x10000000},
    };
    if (s == F::kZero && d == F::kOne) return keep = true;
    for (const Row& r : kRows)
        if (r.s == s && r.d == d) return word = r.word, pass2 = r.pass2, true;
    return false;
}

bool reflexive(PipeCompare f) { return f == PipeCompare::kEqual || f == PipeCompare::kLessEqual || f == PipeCompare::kGreaterEqual || f == PipeCompare::kAlways; }

struct Draw {
    uint32_t c_off = 0, c_pitch = 0, z_off = 0, z_pitch = 0;
    bool z = false;
    pipe::Rect clip{};
    uint32_t ctl = 0, ctl2 = 0, pass2 = 0, alpha = kAlphaOff, fog = ~0u;
    bool fogged = false;
    Env env;
    // the texture: levels, filters and the level of detail as GL 1.2 3.8.8 picks it per triangle
    bool tex = false, mip = false, one_row = false, repeat[2] = {};
    TexFmt f;
    Layout l;
    uint32_t base = 0, first = 0, last = 0, tw = 0, th = 0, w = 0, h = 0;
    PipeFilter mag = PipeFilter::kNearest, min = PipeFilter::kNearest;
    float bias = 0, min_lod = 0, max_lod = 0, c_thresh = 0;
};

uint32_t wrap_bits(const FbDev* dev, PipeWrap w, bool linear, bool u, bool& repeat) {
    repeat = w == PipeWrap::kRepeat;
    if (w == PipeWrap::kClamp && linear) note(dev, "GL_CLAMP with a linear filter");
    else if (w == PipeWrap::kMirroredRepeat) note(dev, "mirrored repeat");
    else if (w != PipeWrap::kRepeat && w != PipeWrap::kClampToEdge && w != PipeWrap::kClamp) note(dev, "texture border colour");
    return repeat ? (u ? kCtlWrapURepeat : kCtlWrapVRepeat) : (u ? kCtlWrapUClamp : kCtlWrapVClamp);
}

// False with nothing to draw; failed: declined
bool prepare(RivaDev* d, const pipe::State& st, Draw& dr, bool& failed) {
    const FbDev* dev = &d->base;
    const pipe::Fixed& f = *st.ff;
    failed = true;
    if (!st.ncolor || !st.color[0].valid()) return pipe_decline(*dev, "riva: no colour target");
    const pipe::Surface& cs = st.color[0];
    if (cs.fmt != PipeFmt::kB5G5R5A1Unorm || !linear_of(cs, dr.c_off, dr.c_pitch)) return pipe_decline(*dev, "riva: colour target", static_cast<uint32_t>(cs.fmt));
    uint32_t w = cs.width, h = cs.height;
    dr.z = st.ds.depth_test && st.zs.valid();
    if (dr.z) {
        if (st.zs.fmt != PipeFmt::kZ16Unorm) {
            note(dev, "depth buffer of another size than the colour pixels"), dr.z = false;
        } else {
            if (!linear_of(st.zs, dr.z_off, dr.z_pitch)) return pipe_decline(*dev, "riva: depth target");
            w = fm::min(w, st.zs.width), h = fm::min(h, st.zs.height);
        }
    }
    failed = false;
    if (!fixed::clip_rect(st, w, h, dr.clip)) return false;
    if (st.ds.stencil && st.zs.valid()) note(dev, "stencil");
    if (st.rs.flags & abi::kPipeRsPolyStipple) note(dev, "polygon stipple");
    if (pipe::color_sum(f)) note(dev, "secondary colour");

    // depth, alpha test, blending, then the texture as the vendor composes the control word
    const bool zw = dr.z && st.ds.depth_write;
    uint32_t ctl = dr.z ? kCtlBase | kCtlZ | (static_cast<uint32_t>(st.ds.depth_func) + 1) << kCtlZFuncShift | (zw ? kCtlZWrite : 0u) : kCtlNoZ;
    if (f.alpha_func != PipeCompare::kAlways) {
        ctl = ((ctl & 0xfbfffcffu) | 0x100u) ^ 0x01000000u;
        if (zw) ctl = (ctl & ~0x00700000u) | kCtlZWriteAlpha;
        dr.alpha = fixed::unorm8(f.alpha_ref) | (static_cast<uint32_t>(f.alpha_func) + 1) << kAlphaFuncShift;
    }
    const pipe::Blend& b = st.blend[0];
    bool keep = (b.color_mask & 7u) == 0;
    if ((b.color_mask & 7u) != 7u && !keep) note(dev, "colour mask");
    if (b.logic && b.logic_op != abi::PipeLogicOp::kCopy) note(dev, "logic operation");
    uint32_t word = kCtlBlendOff;
    if (b.enable && !b.logic) {
        if (b.eq_rgb != abi::PipeBlendEq::kAdd || b.eq_a != abi::PipeBlendEq::kAdd) note(dev, "blend equation");
        if (b.src_a != b.src_rgb || b.dst_a != b.dst_rgb) note(dev, "separate alpha blending");
        bool none = false;
        if (!blend_of(b.src_rgb, b.dst_rgb, word, dr.pass2, none)) note(dev, "blend factor"), word = kCtlBlendOff;
        keep |= none;
    }
    ctl |= word;
    if (keep) ctl &= ~0x07000000u;
    if (f.fog != abi::PipeFog::kOff) {
        const float c[4] = {f.fog_color[0], f.fog_color[1], f.fog_color[2], 1.0f};
        dr.fog = fixed::pack_constant(c), dr.fogged = true;
    }

    const uint32_t units = tnl::tex_units(st);
    if (units & ~1u) note(dev, "texture units");
    if (units & 1u) {
        const pipe::Texture& t = st.tex[1][0].tex;
        const pipe::Sampler& m = st.tex[1][0].samp;
        if ((t.target != PipeTexTarget::k2D && t.target != PipeTexTarget::k1D) || !t.driver_layout || !tex_fmt(t.fmt, dr.f) || !dr.l.init(t) ||
            t.mem.vram + dr.l.bytes > dev->vram_bytes || (t.mem.vram & (kTexAlign - 1)))
            return failed = true, pipe_decline(*dev, "riva: texture", static_cast<uint32_t>(t.fmt));
        if (!env_of(f.unit[0].env, dr.f.alpha, dr.env)) note(dev, "texture environment");
        const uint32_t top = t.levels - 1;
        dr.tex = true, dr.base = static_cast<uint32_t>(t.mem.vram), dr.w = t.width, dr.h = t.height;
        dr.first = fm::min(t.base_level, top), dr.last = fm::max(fm::min(t.max_level, top), dr.first);
        dr.mip = m.mip != abi::PipeMipFilter::kNone && dr.last > dr.first;
        if (dr.mip && m.mip == abi::PipeMipFilter::kLinear) note(dev, "linear filter between levels");
        dr.mag = m.mag, dr.min = tnl::min_filter(m), dr.bias = m.lod_bias, dr.min_lod = m.min_lod, dr.max_lod = m.max_lod;
        dr.tw = dim(t.width, dr.first), dr.th = dim(t.height, dr.first);
        dr.c_thresh = m.mag == PipeFilter::kLinear && dr.mip && m.min == PipeFilter::kNearest ? 0.5f : 0.0f;
        const bool linear = dr.mag == PipeFilter::kLinear || dr.min == PipeFilter::kLinear;
        dr.one_row = t.target == PipeTexTarget::k1D;
        ctl |= wrap_bits(dev, m.wrap[0], linear, true, dr.repeat[0]);
        ctl |= dr.one_row ? kCtlWrapVRepeat : wrap_bits(dev, m.wrap[1], linear, false, dr.repeat[1]);
    } else {
        ctl |= kCtlWrapUClamp | kCtlWrapVClamp; // the white 4x4 of the vendor
    }
    dr.ctl = ctl;
    // the second pass adds the source to what the first left; its depth test passes where the first one wrote
    dr.ctl2 = (ctl & 0x0ffff2ffu) | dr.pass2;
    if (zw) {
        dr.ctl2 &= ~0x00700000u;
        if (!reflexive(st.ds.depth_func)) dr.ctl2 = (dr.ctl2 & ~(0xfu << kCtlZFuncShift)) | (static_cast<uint32_t>(PipeCompare::kEqual) + 1) << kCtlZFuncShift;
    }
    return true;
}

// Level of a triangle (GL 1.2 3.8.5-3.8.8 at its centroid) and whether the minification filter applies
uint32_t pick_level(const Draw& d, const float (&x)[3], const float (&y)[3], const double (&u)[3], const double (&v)[3], const double (&q)[3], bool& minify) {
    minify = false;
    const double x1 = x[1] - x[0], y1 = y[1] - y[0], x2 = x[2] - x[0], y2 = y[2] - y[0], area = x1 * y2 - x2 * y1;
    const double qc = (q[0] + q[1] + q[2]) / 3.0;
    if (area == 0.0 || !(qc > 0.0)) return d.first;
    const double uc = (u[0] + u[1] + u[2]) / 3.0 / qc, vc = (v[0] + v[1] + v[2]) / 3.0 / qc, ia = 1.0 / area;
    const double dqdx = ((q[1] - q[0]) * y2 - (q[2] - q[0]) * y1) * ia, dqdy = ((q[2] - q[0]) * x1 - (q[1] - q[0]) * x2) * ia;
    const double dudx = (((u[1] - u[0]) * y2 - (u[2] - u[0]) * y1) * ia - uc * dqdx) / qc;
    const double dudy = (((u[2] - u[0]) * x1 - (u[1] - u[0]) * x2) * ia - uc * dqdy) / qc;
    const double dvdx = (((v[1] - v[0]) * y2 - (v[2] - v[0]) * y1) * ia - vc * dqdx) / qc;
    const double dvdy = (((v[2] - v[0]) * x1 - (v[1] - v[0]) * x2) * ia - vc * dqdy) / qc;
    const double rx = dudx * dudx + dvdx * dvdx, ry = dudy * dudy + dvdy * dvdy, rho2 = rx > ry ? rx : ry;
    float lambda = rho2 > 0.0 ? 0.5f * fm::log2(static_cast<float>(rho2)) : -1e30f;
    lambda = fm::clamp(lambda + d.bias, d.min_lod, d.max_lod);
    if (!(lambda > d.c_thresh)) return d.first;
    minify = true;
    if (!d.mip || !(lambda > 0.5f)) return d.first;
    const float n = static_cast<float>(d.last - d.first);
    const uint32_t i = lambda < n + 0.5f ? static_cast<uint32_t>(fm::ceil(lambda + 0.5f)) - 1u : d.last - d.first;
    return d.first + i;
}

void d3d(RivaDev* d, uint32_t i, uint32_t v) {
    Nv3& n = g_nv3;
    if (n.d3d_valid && n.d3d[i] == v) return;
    nv3_mthd(d, kScD3d, kD3dTexOffset + 4 * i, v);
    n.d3d[i] = v;
}
void set_d3d(RivaDev* d, uint32_t off, uint32_t fmt, uint32_t ctl, const Draw& dr) {
    d3d(d, 0, off), d3d(d, 1, fmt), d3d(d, 2, kD3dFilterDefault), d3d(d, 3, dr.fog), d3d(d, 4, ctl), d3d(d, 5, dr.alpha);
    g_nv3.d3d_valid = true;
}

// Three records in slots 0, 1 and 2 as the vendor sends them: the words 0x000 and 0x001 store, 0x102 draws
constexpr uint32_t kWords[3] = {0x000, 0x001, 0x102};
void records(RivaDev* d, const uint32_t (&rec)[3][kD3dVertexWords], uint32_t from) {
    for (uint32_t k = from; k < 3; ++k)
        for (uint32_t i = 0; i < kD3dVertexWords; ++i) nv3_mthd(d, kScD3d, d3d_vertex(k) + 4 * i, rec[k][i]);
}

// Screen and texture coordinates of the triangle at first; false for one without area, which traps in PGRAPH's setup
bool tri_coords(const Draw& dr, const tnl::Batch& b, uint32_t first, float (&xs)[3], float (&ys)[3], double (&s)[3], double (&t)[3], double (&wq)[3],
                double (&us)[3], double (&vs)[3]) {
    const tnl::Vertex* v[3] = {&b.vertex(first), &b.vertex(first + 1), &b.vertex(first + 2)};
    const double area = (double{v[1]->x} - v[0]->x) * (double{v[2]->y} - v[0]->y) - (double{v[2]->x} - v[0]->x) * (double{v[1]->y} - v[0]->y);
    if (area == 0.0) return false;
    for (uint32_t k = 0; k < 3; ++k) {
        xs[k] = v[k]->x, ys[k] = v[k]->y, wq[k] = v[k]->rhw, s[k] = t[k] = 0;
        if (dr.tex && b.units) {
            const float* tc = b.tex(first + k, 0);
            wq[k] = double{v[k]->rhw} * tc[3], s[k] = double{tc[0]} / tc[3], t[k] = dr.one_row ? 0.5 : double{tc[1]} / tc[3];
        }
        us[k] = s[k] * dr.tw * wq[k], vs[k] = t[k] * dr.th * wq[k];
    }
    return true;
}

// The level of the triangle at first, and whether its filter is linear on a level that is not square
uint32_t tri_level(const Draw& dr, const float (&xs)[3], const float (&ys)[3], const double (&us)[3], const double (&vs)[3], const double (&wq)[3], bool& linear,
                   bool& oblong) {
    bool minify = false;
    const uint32_t level = pick_level(dr, xs, ys, us, vs, wq, minify), lg = dr.l.log2[level];
    linear = (minify ? dr.min : dr.mag) == PipeFilter::kLinear;
    oblong = linear && (dim(dr.w, level) != 1u << lg || dim(dr.h, level) != 1u << lg);
    return level;
}

// Whether a textured triangle of b has a linear filter on a level that is not square
bool oblong_linear(const Draw& dr, const tnl::Batch& b) {
    for (uint32_t first = 0; dr.tex && first + 3 <= b.verts; first += 3) {
        float xs[3], ys[3];
        double s[3], t[3], wq[3], us[3], vs[3];
        bool linear, oblong;
        if (tri_coords(dr, b, first, xs, ys, s, t, wq, us, vs) && (tri_level(dr, xs, ys, us, vs, wq, linear, oblong), oblong)) return true;
    }
    return false;
}

bool nv3_draw_tris(FbDev* self, const pipe::State& st, const tnl::Batch& b) {
    RivaDev* d = dev_of(self);
    if (d->dead) return pipe_decline(*self, "riva: engine locked up");
    Draw dr;
    bool failed = false;
    if (!prepare(d, st, dr, failed)) return !failed;
    if (b.verts < 3) return true;
    nv3_slot(d, kSlotColor, dr.c_off, dr.c_pitch, Nv3Surf::k16);
    if (dr.z) nv3_slot(d, kSlotZeta, dr.z_off, dr.z_pitch, Nv3Surf::kY16);
    nv3_set_clip(d, dr.clip.x, dr.clip.y, dr.clip.w, dr.clip.h);
    for (uint32_t first = 0; first + 3 <= b.verts; first += 3) {
        const tnl::Vertex* v[3] = {&b.vertex(first), &b.vertex(first + 1), &b.vertex(first + 2)};
        float xs[3], ys[3];
        double s[3], t[3], wq[3], us[3], vs[3];
        if (!tri_coords(dr, b, first, xs, ys, s, t, wq, us, vs)) continue;
        uint32_t off = d->scratch_off, fmt = kTexMinLog2 << kTfMaxShift | kTexMinLog2 << kTfMinShift | kTfX1R5G5B5 << kTfFormatShift, ctl = dr.ctl, ctl2 = dr.ctl2;
        double ds = 0, dt = 0;
        if (dr.tex) {
            bool linear, oblong;
            const uint32_t level = tri_level(dr, xs, ys, us, vs, wq, linear, oblong), lg = dr.l.log2[level];
            if (oblong) note(self, "linear filter of a texture that is not square");
            off = dr.base + dr.l.off[level], fmt = lg << kTfMaxShift | lg << kTfMinShift | dr.f.hw << kTfFormatShift;
            if (linear) ctl |= kCtlLinear, ctl2 |= kCtlLinear;
            // coordinates of repeating axes near 0 like the vendor's; the bilinear filter has its texel origin at the corner
            if (dr.repeat[0]) ds = fm::floor_d(fm::min(fm::min(s[0], s[1]), s[2]));
            if (dr.repeat[1]) dt = fm::floor_d(fm::min(fm::min(t[0], t[1]), t[2]));
            if (linear) ds += 0.5 / (1u << lg), dt += 0.5 / (1u << lg);
        }
        uint32_t rec[3][kD3dVertexWords];
        for (uint32_t k = 0; k < 3; ++k) {
            uint32_t c = v[k]->argb;
            if (dr.env.rgb_white) c |= 0x00ffffffu;
            if (dr.env.a_white) c |= 0xff000000u;
            const uint32_t fog = dr.fogged ? 255u - (v[k]->spec >> 24) : 0u;
            const float rhw = wq[k] > 0.0 ? static_cast<float>(wq[k]) : 1.0f / 65536.0f;
            rec[k][0] = fog << 24 | kWords[k], rec[k][1] = c, rec[k][2] = fm::bits(v[k]->x), rec[k][3] = fm::bits(v[k]->y);
            rec[k][4] = fm::bits(fm::clamp(v[k]->z, 0.0f, 1.0f)), rec[k][5] = fm::bits(rhw);
            rec[k][6] = fm::bits(static_cast<float>(s[k] - ds)), rec[k][7] = fm::bits(static_cast<float>(t[k] - dt));
        }
        set_d3d(d, off, fmt, ctl, dr);
        records(d, rec, 0);
        if (dr.pass2) set_d3d(d, off, fmt, ctl2, dr), records(d, rec, 2);
        ++d->triangles;
    }
    return true;
}

uint32_t pack_555(const float* c) {
    auto q = [&](int i) { return static_cast<uint32_t>(fm::iround(fm::clamp(c[i], 0.0f, 1.0f) * 31.0f)); };
    return q(0) << 10 | q(1) << 5 | q(2);
}

bool nv3_pipe_clear(FbDev* self, pipe::State& st, const pipe::Clear& clr) {
    RivaDev* d = dev_of(self);
    if (d->dead) return pipe_decline(*self, "riva: engine locked up");
    const bool all = clr.mask & abi::kPipeClearNoMasks;
    pipe::Rect r;
    uint32_t off = 0, pitch = 0;
    if (const pipe::Surface& cs = st.color[0]; (clr.mask & abi::kPipeClearColor) && st.ncolor && cs.valid()) {
        const uint32_t mask = all ? 7u : st.blend[0].color_mask & 7u;
        if (cs.fmt != PipeFmt::kB5G5R5A1Unorm || !linear_of(cs, off, pitch)) return pipe_decline(*self, "riva: clear target", static_cast<uint32_t>(cs.fmt));
        if (mask && mask != 7u) return pipe_decline(*self, "riva: clear with a colour mask");
        if (mask && fixed::clip_rect(st, cs.width, cs.height, r) && !nv3_fill(d, {off, pitch, 2}, r.x, r.y, r.w, r.h, pack_555(clr.color)))
            return pipe_decline(*self, "riva: clear");
    }
    if (const pipe::Surface& zs = st.zs; (clr.mask & abi::kPipeClearDepth) && zs.valid() && (all || st.ds.depth_write)) {
        if (zs.fmt != PipeFmt::kZ16Unorm || !linear_of(zs, off, pitch)) return pipe_decline(*self, "riva: clear depth target");
        const auto z = static_cast<uint16_t>(static_cast<double>(fm::clamp(clr.depth, 0.0f, 1.0f)) * 65535.0 + 0.5);
        if (fixed::clip_rect(st, zs.width, zs.height, r) && !nv3_clear_y16(d, off, pitch, r.x, r.y, r.w, r.h, z)) return pipe_decline(*self, "riva: clear depth");
    }
    return true;
}

uint64_t nv3_tex_size(FbDev*, const pipe::Texture& t) {
    TexFmt f;
    Layout l;
    if (t.depth != 1 || t.samples > 1 || (t.target != PipeTexTarget::k2D && t.target != PipeTexTarget::k1D) || !tex_fmt(t.fmt, f) || !l.init(t)) return 0;
    return l.bytes;
}

// Texels through the aperture after the engine finished: a texel of a level and its copies along the shorter side
bool tex_rows(RivaDev* d, const pipe::Texture& t, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint8_t* data, bool write) {
    const uint32_t cpp = pipe::fmt_info(t.fmt).bytes;
    if (layer || !w || !h) return false;
    nv3_wait_idle(&d->base);
    if (t.pitch || !t.driver_layout) {
        const uint32_t pitch = t.pitch ? t.pitch : t.width * cpp;
        if (t.mem.vram + uint64_t{y + h - 1} * pitch + uint64_t{x + w} * cpp > d->base.vram_bytes) return false;
        for (uint32_t j = 0; j < h; ++j) vram_bytes(d, static_cast<uint32_t>(t.mem.vram + uint64_t{y + j} * pitch + x * cpp), data + size_t{j} * w * cpp, w * cpp, write);
        return true;
    }
    TexFmt f;
    Layout l;
    if (!tex_fmt(t.fmt, f) || !l.init(t) || level >= l.levels || t.mem.vram + l.bytes > d->base.vram_bytes) return false;
    const uint32_t lw = dim(t.width, level), lh = dim(t.height, level), side = 1u << l.log2[level], rx = side / lw, ry = side / lh;
    if (x + w > lw || y + h > lh) return false;
    const uint32_t base = static_cast<uint32_t>(t.mem.vram) + l.off[level];
    for (uint32_t j = 0; j < h; ++j)
        for (uint32_t i = 0; i < w; ++i, data += 2) {
            const uint32_t tx = (x + i) * rx, ty = (y + j) * ry;
            if (!write) {
                vram_bytes(d, base + 2 * morton(tx, ty), data, 2, false);
                continue;
            }
            for (uint32_t cy = 0; cy < ry; ++cy)
                for (uint32_t cx = 0; cx < rx; ++cx) vram_bytes(d, base + 2 * morton(tx + cx, ty + cy), data, 2, true);
        }
    return true;
}
bool nv3_tex_write(FbDev* self, const pipe::Texture& t, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w, uint32_t h, const void* data) {
    return tex_rows(dev_of(self), t, level, layer, x, y, w, h, const_cast<uint8_t*>(static_cast<const uint8_t*>(data)), true);
}
bool nv3_tex_read(FbDev* self, const pipe::Texture& t, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w, uint32_t h, void* data) {
    return tex_rows(dev_of(self), t, level, layer, x, y, w, h, static_cast<uint8_t*>(data), false);
}

bool nv3_pipe_blit(FbDev* self, const pipe::Surface& ds, const pipe::Rect& dr, const pipe::Surface& ss, const pipe::Rect& sr, abi::PipeFilter, bool mirror_x,
                   bool mirror_y) {
    uint32_t doff = 0, dpitch = 0, soff = 0, spitch = 0;
    const uint32_t cpp = pipe::fmt_info(ds.fmt).bytes;
    if (mirror_x || mirror_y || ds.fmt != ss.fmt || dr.w != sr.w || dr.h != sr.h) return pipe_decline(*self, "blit: scaled, mirrored or converting");
    if (!linear_of(ds, doff, dpitch) || !linear_of(ss, soff, spitch)) return pipe_decline(*self, "blit: layout");
    if (!nv3_copy(dev_of(self), {doff, dpitch, cpp}, dr.x, dr.y, {soff, spitch, cpp}, sr.x, sr.y, sr.w, sr.h)) return pipe_decline(*self, "blit: 2D engine");
    return true;
}

void nv3_caps(FbDev*, abi::PipeCaps& c) {
    using F = PipeBlendFactor;
    c.level = static_cast<uint32_t>(abi::PipeLevel::kFixed);
    c.features = abi::kPipeFeatHw;
    c.max_tex_size = 1u << kMaxLog2, c.max_fs_units = 1, c.max_targets = 1, c.max_attribs = pipe::kMaxAttribs;
    c.max_point_size = c.max_line_width = fm::bits(64.0f);
    c.env_ops = bit(PipeEnvOp::kReplace) | bit(PipeEnvOp::kModulate);
    c.blend_src = c.blend_dst = bit(F::kZero) | bit(F::kOne) | bit(F::kSrcAlpha) | bit(F::kOneMinusSrcAlpha);
    c.blend_eqs = bit(abi::PipeBlendEq::kAdd), c.stencil_ops = 0;
    c.tex_wraps = bit(PipeWrap::kRepeat) | bit(PipeWrap::kClampToEdge) | bit(PipeWrap::kClamp);
    c.fixed_flags = 0;
}

uint32_t nv3_fmt_caps(FbDev*, PipeFmt f) {
    uint32_t c = pipe::fmt_is_vertex(f) ? abi::kFmtCapVertex : 0u;
    TexFmt t;
    if (tex_fmt(f, t)) c |= abi::kFmtCapFilter;
    if (f == PipeFmt::kB5G5R5A1Unorm) c |= abi::kFmtCapRender | abi::kFmtCapBlend;
    return f == PipeFmt::kZ16Unorm ? c | abi::kFmtCapRender : c;
}

// FbDev::fixed_exact: the notes of prepare, except closest modes of common paths (docs/gpu-3d-interface.md)
bool nv3_fixed_exact(FbDev* self, const pipe::State& st) {
    static const char* const kKept[] = {"GL_CLAMP with a linear filter", "linear filter between levels", nullptr};
    return fixed_exact_by_notes(*self, [&] {
        Draw dr;
        bool failed;
        prepare(dev_of(self), st, dr, failed);
        self->fixed_batch_check = dr.tex && (dr.min == PipeFilter::kLinear || dr.mag == PipeFilter::kLinear);
    }, kKept);
}

// FbDev::fixed_batch_exact: no linear filter on a level of b's triangles that is not square
bool nv3_fixed_batch_exact(FbDev* self, const pipe::State& st, const tnl::Batch& b) {
    Draw dr;
    bool failed, on = false;
    fixed_exact_by_notes(*self, [&] { on = prepare(dev_of(self), st, dr, failed); });
    return !on || !oblong_linear(dr, b) || pipe_decline(*self, "linear filter of a texture that is not square");
}

// A texel of a level: squares of the longer side in Morton order, the shorter side's texels repeated
void square_texel(const pipe::TexelView& v, uint32_t x, uint32_t y, uint32_t, float out[4]) {
    RivaDev* d = static_cast<RivaDev*>(const_cast<void*>(v.ctx));
    const uint32_t log2 = fixed::log2_floor(v.width > v.height ? v.width : v.height), side = 1u << (log2 > kTexMinLog2 ? log2 : kTexMinLog2);
    uint8_t px[2];
    vram_bytes(d, static_cast<uint32_t>(v.off) + 2 * morton(x * (side / v.width), y * (side / v.height)), px, 2, false);
    if (!gpu::sw::texel_unpack(v.fmt, px, out)) out[0] = out[1] = out[2] = 0.0f, out[3] = 1.0f;
}

// FbDev::cpu_tex_view: Morton squares, texel by texel
bool nv3_cpu_tex_view(FbDev* self, const pipe::Texture& t, uint32_t level, pipe::TexelView& v) {
    TexFmt f;
    Layout l;
    if (!t.driver_layout || !tex_fmt(t.fmt, f) || !l.init(t) || level >= l.levels || t.mem.vram + l.bytes > self->vram_bytes) return false;
    v.off = t.mem.vram + l.off[level], v.width = dim(t.width, level), v.height = dim(t.height, level), v.fmt = t.fmt;
    v.slice = 2u << 2 * l.log2[level], v.texel = square_texel, v.ctx = dev_of(self);
    return true;
}

} // namespace

void nv3_init_pipe(FbDev& b) {
    b.tnl_coord_min = -kCoordRange, b.tnl_coord_max = kCoordRange - 1.0f;
    b.pipe_caps = nv3_caps, b.pipe_fmt_caps = nv3_fmt_caps;
    b.pipe_tex_size = nv3_tex_size, b.pipe_zs_size = nullptr;
    b.pipe_tex_write = nv3_tex_write, b.pipe_tex_read = nv3_tex_read;
    b.pipe_clear = nv3_pipe_clear, b.pipe_blit = nv3_pipe_blit, b.draw_tris = nv3_draw_tris;
    b.fixed_exact = nv3_fixed_exact, b.fixed_batch_exact = nv3_fixed_batch_exact, b.cpu_tex_view = nv3_cpu_tex_view;
}

} // namespace fb::riva::nv3
