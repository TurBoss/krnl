// Software drawing of the window-space triangles of the fixed-function T&L layer
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "core/util/sw_pipe_fixed.h"
#include "core/fixed.h"
#include "core/mem.h"
#include "core/util/sw_fmt.h"
#include "core/util/sw_pipe.h"

namespace gpu::sw {

using namespace gpu::shader;
using abi::PipeEnvOp;
using abi::PipeEnvSrc;

namespace {

constexpr uint8_t kX = swz_rep(0), kW = swz_rep(3);
constexpr float kView = 8192.0f; // window coordinates of tnl stay within -2049 and 4097

// Sampler target of a fixed-function unit, false for one GL 1.x cannot sample
bool unit_target(const pipe::TexBinding& b, TexTarget& t) {
    using T = abi::PipeTexTarget;
    const bool cmp = b.samp.compare <= static_cast<uint32_t>(abi::PipeCompare::kAlways);
    switch (b.tex.target) {
    case T::k1D: t = cmp ? TexTarget::kShadow1D : TexTarget::k1D; return true;
    case T::k2D: t = cmp ? TexTarget::kShadow2D : TexTarget::k2D; return true;
    case T::kRect: t = cmp ? TexTarget::kShadowRect : TexTarget::kRect; return true;
    case T::k3D: t = TexTarget::k3D; return !cmp;
    case T::kCube: t = TexTarget::kCube; return !cmp;
    default: return false;
    }
}

// Units an environment reads, beside its own
uint32_t env_reads(const abi::PipeTexEnv& e) {
    uint32_t m = 0;
    const bool dot = e.op_rgb == static_cast<uint32_t>(PipeEnvOp::kDot3Rgba);
    for (uint32_t i = 0; i < 3; ++i) {
        if (e.src_rgb[i] >= static_cast<uint32_t>(PipeEnvSrc::kTexture0)) m |= 1u << (e.src_rgb[i] - static_cast<uint32_t>(PipeEnvSrc::kTexture0));
        if (!dot && e.src_a[i] >= static_cast<uint32_t>(PipeEnvSrc::kTexture0)) m |= 1u << (e.src_a[i] - static_cast<uint32_t>(PipeEnvSrc::kTexture0));
    }
    return m;
}

// Units that blend: a crossbar source of a unit without a texture disables the unit (ARB_texture_env_crossbar)
uint32_t blending_units(const pipe::Fixed& f, uint32_t units) {
    uint32_t m = 0;
    for (uint32_t u = 0; u < abi::kPipeFixedUnits; ++u)
        if ((units >> u & 1) && !(env_reads(f.unit[u].env) & ~units)) m |= 1u << u;
    return m;
}

struct Fs {
    Module& m;
    const pipe::Fixed& f;
    float steps; // alpha_test_steps() of the target
    uint32_t prim = 0, cur = 0, one = 0, half = 0;
    uint32_t tex[abi::kPipeFixedUnits] = {};

    // An argument of unit u into a new temp: rgb (or alpha in w when alpha)
    uint32_t arg(uint32_t u, uint32_t src, uint32_t operand, bool alpha) {
        const uint32_t r = m.temp();
        Src s;
        switch (static_cast<PipeEnvSrc>(src)) {
        case PipeEnvSrc::kTexture: s = rsrc(tex[u]); break;
        case PipeEnvSrc::kConstant: s = csrc(0, u); break;
        case PipeEnvSrc::kPrimary: s = isrc(prim); break;
        case PipeEnvSrc::kPrevious: s = rsrc(cur); break;
        default: s = rsrc(tex[src - static_cast<uint32_t>(PipeEnvSrc::kTexture0)]); break;
        }
        if (alpha || operand >= 2) s = swizzled(s, kW);
        if (operand & 1) m.emit(Op::kAdd, rdst(r), msrc(one), neg(s));
        else m.emit(Op::kMov, rdst(r), s);
        return r;
    }

    // Result of a combiner function in the components `mask` of r, scaled and clamped
    void combine(uint32_t u, uint32_t op, const uint32_t* src, const uint32_t* operand, uint32_t shift, bool alpha,
                 uint8_t mask, uint32_t r) {
        uint32_t a[3] = {};
        const uint32_t n = op == static_cast<uint32_t>(PipeEnvOp::kReplace) ? 1 : op == static_cast<uint32_t>(PipeEnvOp::kInterpolate) ? 3 : 2;
        for (uint32_t i = 0; i < n; ++i) a[i] = arg(u, src[i], operand[i], alpha);
        const uint32_t t = m.temp();
        switch (static_cast<PipeEnvOp>(op)) {
        case PipeEnvOp::kReplace: m.emit(Op::kMov, rdst(t), rsrc(a[0])); break;
        case PipeEnvOp::kModulate: m.emit(Op::kMul, rdst(t), rsrc(a[0]), rsrc(a[1])); break;
        case PipeEnvOp::kAdd: m.emit(Op::kAdd, rdst(t), rsrc(a[0]), rsrc(a[1])); break;
        case PipeEnvOp::kAddSigned:
            m.emit(Op::kAdd, rdst(t), rsrc(a[0]), rsrc(a[1]));
            m.emit(Op::kAdd, rdst(t), rsrc(t), neg(msrc(half)));
            break;
        case PipeEnvOp::kInterpolate: // a0 * a2 + a1 * (1 - a2)
            m.emit(Op::kAdd, rdst(t), rsrc(a[0]), neg(rsrc(a[1])));
            m.emit(Op::kMad, rdst(t), rsrc(t), rsrc(a[2]), rsrc(a[1]));
            break;
        case PipeEnvOp::kSubtract: m.emit(Op::kAdd, rdst(t), rsrc(a[0]), neg(rsrc(a[1]))); break;
        default: // 4 * ((a0.r - 0.5) * (a1.r - 0.5) + ...), in every component
            m.emit(Op::kAdd, rdst(a[0], 7), rsrc(a[0]), neg(msrc(half)));
            m.emit(Op::kAdd, rdst(a[1], 7), rsrc(a[1]), neg(msrc(half)));
            m.emit(Op::kDp3, rdst(t), rsrc(a[0]), rsrc(a[1]));
            shift += 2;
            break;
        }
        const uint32_t k = m.imm_f(static_cast<float>(1u << shift), 0.0f, 0.0f, 0.0f);
        Dst d = rdst(r, mask);
        d.sat = true;
        m.emit(Op::kMul, d, rsrc(t), msrc(k, kX));
    }

    bool build(uint32_t units, const pipe::TexBinding* binds) {
        m.stage = Stage::kFragment;
        m.color0_all = true;
        m.cbuf(0, kFixedSlots);
        one = m.imm_f(1.0f, 1.0f, 1.0f, 1.0f), half = m.imm_f(0.5f, 0.5f, 0.5f, 0.5f);
        prim = m.input(Sem::kColor, 0);
        cur = m.temp();
        m.emit(Op::kMov, rdst(cur), isrc(prim));
        for (uint32_t u = 0; u < abi::kPipeFixedUnits; ++u) {
            if (!(units >> u & 1)) continue;
            TexTarget target;
            if (!unit_target(binds[u], target)) return false;
            const uint32_t tc = m.input(Sem::kTexCoord, static_cast<uint8_t>(u));
            m.sampler(static_cast<uint8_t>(u), target);
            tex[u] = m.temp();
            Src c = isrc(tc);
            if (target == TexTarget::kShadow1D) c = swizzled(c, swz(0, 2, 2, 3)); // the reference r after s
            Inst& i = m.emit(target == TexTarget::kCube ? Op::kTex : Op::kTxp, rdst(tex[u]), c);
            i.unit = static_cast<uint8_t>(u), i.target = target;
        }
        const uint32_t blend = blending_units(f, units);
        for (uint32_t u = 0; u < abi::kPipeFixedUnits; ++u) {
            if (!(blend >> u & 1)) continue;
            const abi::PipeTexEnv& e = f.unit[u].env;
            if (e.op_rgb > static_cast<uint32_t>(PipeEnvOp::kDot3Rgba) || e.op_a > static_cast<uint32_t>(PipeEnvOp::kSubtract)) return false;
            const uint32_t r = m.temp();
            if (e.op_rgb == static_cast<uint32_t>(PipeEnvOp::kDot3Rgba)) {
                // ALPHA_SCALE scales the alpha of the dot product
                combine(u, e.op_rgb, e.src_rgb, e.operand_rgb, e.shift_rgb, false, 7, r);
                combine(u, e.op_rgb, e.src_rgb, e.operand_rgb, e.shift_a, false, 8, r);
            } else {
                combine(u, e.op_rgb, e.src_rgb, e.operand_rgb, e.shift_rgb, false, 7, r);
                combine(u, e.op_a, e.src_a, e.operand_a, e.shift_a, true, 8, r);
            }
            cur = r;
        }
        if (pipe::color_sum(f)) {
            Dst d = rdst(cur, 7);
            d.sat = true;
            m.emit(Op::kAdd, d, rsrc(cur), isrc(m.input(Sem::kColor, 1)));
        }
        if (f.fog != abi::PipeFog::kOff) { // mix(fog colour, c, factor)
            const uint32_t t = m.temp();
            m.emit(Op::kAdd, rdst(t, 7), rsrc(cur), neg(csrc(0, kFixedFogSlot)));
            m.emit(Op::kMad, rdst(cur, 7), rsrc(t), isrc(m.input(Sem::kFog, 0, Interp::kSmooth, 1), kX), csrc(0, kFixedFogSlot));
        }
        using C = abi::PipeCompare;
        if (f.alpha_func == C::kNever) {
            m.emit(Op::kKill);
        } else if (f.alpha_func != C::kAlways) {
            // kill where the test fails
            constexpr Op kFail[] = {Op::kNop, Op::kSge, Op::kSne, Op::kSgt, Op::kSle, Op::kSeq, Op::kSlt};
            const uint32_t t = m.temp();
            Src a = rsrc(cur, kW);
            if (steps != 0.0f) { // fixed-point targets compare the alpha rounded to their representation
                const float n = steps < 0.0f ? -steps : steps;
                if (steps < 0.0f) {
                    m.emit(Op::kMax, rdst(t, 1), a, msrc(m.imm_f(-1.0f, 0.0f, 0.0f, 0.0f), kX));
                    m.emit(Op::kMin, rdst(t, 1), rsrc(t, kX), msrc(one, kX));
                } else {
                    Dst d = rdst(t, 1);
                    d.sat = true;
                    m.emit(Op::kMov, d, a);
                }
                const uint32_t k = m.imm_f(n, 0.5f, 0.0f, 0.0f);
                m.emit(Op::kMad, rdst(t, 1), rsrc(t, kX), msrc(k, kX), msrc(k, swz_rep(1)));
                m.emit(Op::kFloor, rdst(t, 1), rsrc(t, kX));
                a = rsrc(t, kX);
            }
            m.emit(kFail[static_cast<uint32_t>(f.alpha_func)], rdst(t, 1), a, csrc(0, kFixedAlphaSlot, kX));
            m.emit(Op::kKill, {}, rsrc(t, kX));
        }
        m.emit(Op::kMov, odst(m.output(Sem::kColor)), rsrc(cur));
        return !m.failed();
    }
};

// Window coordinates to clip space for the viewport of sw_pipe_fixed_draw, the vertex values as they are
bool tris_vertex(uint32_t units, Module& m) {
    m.stage = Stage::kVertex;
    const uint32_t pos = m.input(Sem::kGeneric, 0), col = m.input(Sem::kGeneric, 1), sec = m.input(Sem::kGeneric, 2);
    const uint32_t t = m.temp(), k = m.imm_f(1.0f / kView, 1.0f / kView, 1.0f, 1.0f);
    m.emit(Op::kRcp, rdst(t, 8), isrc(pos, kW));
    m.emit(Op::kMul, rdst(t, 7), isrc(pos), rsrc(t, kW));
    m.emit(Op::kMul, rdst(t, 3), rsrc(t), msrc(k));
    m.emit(Op::kMov, odst(m.output(Sem::kPosition)), rsrc(t));
    m.emit(Op::kMov, odst(m.output(Sem::kColor, 0)), isrc(col));
    m.emit(Op::kMov, odst(m.output(Sem::kColor, 1)), isrc(sec));
    m.emit(Op::kMov, odst(m.output(Sem::kFog, 0, 1), 1), isrc(sec, kW));
    for (uint32_t u = 0; u < units; ++u)
        m.emit(Op::kMov, odst(m.output(Sem::kTexCoord, static_cast<uint8_t>(u))), isrc(m.input(Sem::kGeneric, static_cast<uint8_t>(3 + u))));
    return !m.failed();
}

// What the programs depend on
struct Key {
    uint32_t units, tris_units, fog, sum, alpha;
    float steps;
    uint8_t target[abi::kPipeFixedUnits];
    abi::PipeTexEnv env[abi::kPipeFixedUnits]; // without the constant
    bool operator==(const Key& o) const { return !__builtin_memcmp(this, &o, sizeof(Key)); }
};

struct Entry {
    Key key;
    Module *vs_ir, *fs_ir;
    pipe::Shader *vs, *fs;
};

Vec<Entry> g_cache;
uint32_t g_next = 0; // entry replaced when the cache is full
constexpr uint32_t kCacheEntries = 32;

void drop(Entry& e) {
    if (e.vs) sw_shader_destroy(e.vs);
    if (e.fs) sw_shader_destroy(e.fs);
    gpu::destroy(e.vs_ir), gpu::destroy(e.fs_ir);
    e = {};
}

Key make_key(const pipe::State& st, uint32_t units, uint32_t tris_units) {
    Key k;
    __builtin_memset(&k, 0, sizeof(k));
    const pipe::Fixed& f = *st.ff;
    k.units = units, k.tris_units = tris_units, k.fog = f.fog != abi::PipeFog::kOff, k.sum = pipe::color_sum(f);
    k.alpha = static_cast<uint32_t>(f.alpha_func);
    k.steps = alpha_test_steps(st.ncolor ? st.color[0].fmt : abi::PipeFmt::kNone);
    for (uint32_t u = 0; u < abi::kPipeFixedUnits; ++u) {
        if (!(units >> u & 1)) continue;
        TexTarget t = TexTarget::k2D;
        unit_target(st.tex[1][u], t);
        k.target[u] = static_cast<uint8_t>(t);
        k.env[u] = f.unit[u].env;
        __builtin_memset(k.env[u].constant, 0, sizeof(k.env[u].constant));
    }
    return k;
}

const Entry* programs(const pipe::State& st, uint32_t units, uint32_t tris_units) {
    const Key k = make_key(st, units, tris_units);
    for (const Entry& e : g_cache)
        if (e.key == k) return &e;
    Entry e{};
    e.key = k;
    e.vs_ir = gpu::make<Module>(), e.fs_ir = gpu::make<Module>();
    bool ok = e.vs_ir && e.fs_ir && tris_vertex(tris_units, *e.vs_ir) && fixed_fragment(*st.ff, units, st.tex[1], *e.fs_ir, k.steps) &&
              validate(*e.vs_ir) && validate(*e.fs_ir);
    ok = ok && (e.vs = sw_shader_create(*e.vs_ir)) && (e.fs = sw_shader_create(*e.fs_ir));
    if (!ok) return drop(e), nullptr;
    if (g_cache.size() < kCacheEntries) return g_cache.push(e) ? &g_cache.back() : (drop(e), nullptr);
    Entry& slot = g_cache[g_next];
    g_next = (g_next + 1) % kCacheEntries;
    drop(slot);
    return &(slot = e);
}

} // namespace

float alpha_test_steps(abi::PipeFmt fmt) {
    if (fmt == abi::PipeFmt::kNone) return 255.0f;
    const pipe::FmtInfo& fi = pipe::fmt_info(fmt);
    if (fi.kind != pipe::kUnorm && fi.kind != pipe::kSnorm) return 0.0f;
    ChanLayout l;
    uint32_t b = chan_layout(fmt, l) ? l.bits[3] : fi.comps == 4 ? 8u * fi.bytes / 4u : 0u;
    b = b < 8 ? 8 : b; // m >= 2 is the minimum; 8 as the hardware compares
    return fi.kind == pipe::kSnorm ? -static_cast<float>((1u << (b - 1)) - 1u) : static_cast<float>((1u << b) - 1u);
}

void fixed_constants(const pipe::Fixed& f, float (*out)[4], float steps) {
    for (uint32_t u = 0; u < abi::kPipeFixedUnits; ++u) __builtin_memcpy(out[u], f.unit[u].env.constant, 16);
    out[kFixedFogSlot][0] = f.fog_color[0], out[kFixedFogSlot][1] = f.fog_color[1], out[kFixedFogSlot][2] = f.fog_color[2];
    out[kFixedFogSlot][3] = 0.0f;
    const float r = fmath::clamp(f.alpha_ref, 0.0f, 1.0f), n = steps < 0.0f ? -steps : steps;
    out[kFixedAlphaSlot][0] = steps != 0.0f ? static_cast<float>(static_cast<uint32_t>(r * n + 0.5f)) : f.alpha_ref;
    out[kFixedAlphaSlot][1] = out[kFixedAlphaSlot][2] = out[kFixedAlphaSlot][3] = 0.0f;
}

bool fixed_fragment(const pipe::Fixed& f, uint32_t units, const pipe::TexBinding* tex, Module& out, float steps) {
    out = Module{};
    Fs fs{out, f, steps};
    return fs.build(units, tex);
}

bool sw_pipe_fixed_ok(const pipe::State& st, uint32_t units) {
    if (!st.ff) return false;
    const uint32_t blend = blending_units(*st.ff, units);
    for (uint32_t u = 0; u < abi::kPipeFixedUnits; ++u) {
        TexTarget t;
        const abi::PipeTexEnv& e = st.ff->unit[u].env;
        if ((units >> u & 1) && !unit_target(st.tex[1][u], t)) return false;
        if ((blend >> u & 1) && (e.op_rgb > static_cast<uint32_t>(PipeEnvOp::kDot3Rgba) || e.op_a > static_cast<uint32_t>(PipeEnvOp::kSubtract)))
            return false;
    }
    return true;
}

bool sw_pipe_fixed_draw(pipe::State& st, uint32_t units, const FixedTris& t) {
    if (!st.ff || !t.verts || t.units > abi::kPipeFixedUnits || (units >> t.units)) return false;
    const Entry* e = programs(st, units, t.units);
    if (!e) return false;
    float constants[kFixedSlots][4];
    fixed_constants(*st.ff, constants, e->key.steps);
    st.ff = nullptr, st.edge = {}, st.ib = {}, st.so = {};
    st.gs = st.tcs = st.tes = nullptr, st.gs_ir = st.tcs_ir = st.tes_ir = nullptr;
    st.vs = e->vs, st.fs = e->fs, st.vs_ir = e->vs_ir, st.fs_ir = e->fs_ir;
    st.count_samples = st.count_prims = st.count_stats = st.gfx_stores = false;
    st.vp = {-kView - float(t.x0), -kView - float(t.y0), 2 * kView, 2 * kView, 0.0f, 1.0f}, st.views = 1;
    // tnl did culling, offsets, flat and two-sided colours, clipping; depth only clamps
    pipe::Raster rs;
    rs.flags = abi::kPipeRsClipHalfZ | abi::kPipeRsDepthClamp |
               (st.rs.flags & (abi::kPipeRsFrontCcw | abi::kPipeRsFragCoordLowerLeft | (t.fill ? abi::kPipeRsPolyStipple : 0u)));
    rs.coord_row = st.rs.coord_row;
    // the pattern as the window has it at the origin of the targets
    const uint32_t rows = st.ncolor && st.color[0].valid() ? st.color[0].height : st.zs.height, sx = uint32_t(t.x0) & 31;
    const uint32_t dy = st.rs.flags & abi::kPipeRsFragCoordLowerLeft ? t.height - rows - uint32_t(t.y0) : uint32_t(t.y0);
    for (uint32_t i = 0; i < 32; ++i) {
        const uint32_t r = st.rs.poly_stipple[(i + dy) & 31];
        rs.poly_stipple[i] = sx ? r << sx | r >> (32 - sx) : r;
    }
    st.rs = rs, st.ms = {};
    // points and lines have no facing: the state of the polygon's face
    if (!t.fill && t.back) st.ds.front = st.ds.back;
    else if (!t.fill) st.ds.back = st.ds.front;
    st.cb[1][0] = {reinterpret_cast<const uint8_t*>(constants), {}, sizeof(constants)};
    st.vb[0] = {{reinterpret_cast<uintptr_t>(t.data), uint64_t{t.verts} * t.stride * 4}, t.stride * 4, 0, 0};
    st.nattrib = 0;
    st.attrib[st.nattrib++] = {0, 0, abi::PipeFmt::kR32G32B32A32Float, 0};
    st.attrib[st.nattrib++] = {1, 0, abi::PipeFmt::kB8G8R8A8Unorm, 16};
    st.attrib[st.nattrib++] = {2, 0, abi::PipeFmt::kB8G8R8A8Unorm, 20};
    for (uint32_t u = 0; u < t.units; ++u) st.attrib[st.nattrib++] = {static_cast<uint8_t>(3 + u), 0, abi::PipeFmt::kR32G32B32A32Float, 24 + 16 * u};
    pipe::Draw d;
    d.prim = abi::PipePrim::kTriangles, d.count = t.verts;
    return sw_pipe_draw(nullptr, ~uint64_t{0}, st, d);
}

void sw_pipe_fixed_reset() {
    for (Entry& e : g_cache) drop(e);
    g_cache.clear(), g_next = 0;
}

} // namespace gpu::sw
