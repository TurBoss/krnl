// NVIDIA Tegra20/30 GR3D draw fallback: draws the rasterizer cannot take as GL wants, processed on the CPU
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

// A port of grate_draw_fallback.c: the vertex program runs on the CPU, fallback_geom.cc clips, culls and converts the
// primitives, and the vertices are drawn by the hardware with a pass-through vertex program.

#include "drivers/nvidia-tegra/gr3d_fallback.h"
#include "common/mem.h"

namespace fb::tegra::gr3d {

namespace P = gpu::pipe;
namespace S = gpu::shader;
using abi::PipePrim;
using fallback::line_prim;
using fallback::tri_prim;

namespace {

const uint8_t* mem_cpu(const P::Mem& m) { return m.size ? g_gr3d.drv->cpu(m.vram) : nullptr; }

void destroy_pass(ShaderObj*& o) {
    usr::destroy(o);
    o = nullptr;
}

// Attribute 0 the clip position, then the carried outputs and with aa the coverage geometry as generic aa
ShaderObj* make_pass(Gr3d& g, const ShaderObj& vs, const S::Module& ir, const gpu::Vec<uint32_t>& outs, int16_t aa,
                     const char** why) {
    using S::Op;
    S::Module m;
    m.stage = S::Stage::kVertex;
    m.emit(Op::kMov, S::odst(m.output(S::Sem::kPosition, 0)), S::isrc(m.input(S::Sem::kGeneric, 0)));
    for (uint32_t i = 0; i < outs.size(); ++i) {
        const S::Io& io = ir.outputs[outs[i]];
        const uint32_t in = m.input(S::Sem::kGeneric, static_cast<uint8_t>(i + 1u));
        m.emit(Op::kMov, S::odst(m.output(io.sem, io.index, io.mask), io.mask), S::isrc(in));
    }
    if (aa >= 0) {
        const uint32_t in = m.input(S::Sem::kGeneric, static_cast<uint8_t>(outs.size() + 1u));
        m.emit(Op::kMov, S::odst(m.output(S::Sem::kGeneric, static_cast<uint8_t>(aa))), S::isrc(in));
    }
    m.emit(Op::kRet);
    if (outs.size() + 2u > vp::kAttribs || m.failed() || !S::validate(m)) return *why = "fallback outputs", nullptr;
    ShaderObj* o = usr::make<ShaderObj>();
    if (!o) return *why = "out of memory", nullptr;
    o->stage = S::Stage::kVertex, o->id = new_id(g), o->colors_clamped = vs.colors_clamped;
    o->ok = vp::compile(m, vp::kTegra, o->vp, &o->why);
    if (!o->ok) {
        *why = o->why ? o->why : "fallback program";
        usr::destroy(o);
        return nullptr;
    }
    return o;
}

// A generic index neither stage uses
int16_t free_generic(const S::Module& vs, const S::Module& fs) {
    uint32_t n = 0;
    for (const S::Io& io : vs.outputs)
        if (io.sem == S::Sem::kGeneric && io.index + 1u > n) n = io.index + 1u;
    for (const S::Io& io : fs.inputs)
        if (io.sem == S::Sem::kGeneric && io.index + 1u > n) n = io.index + 1u;
    return n < 256 ? static_cast<int16_t>(n) : int16_t{-1};
}

PipePrim run_prim(fallback::Kind k) {
    switch (k) {
    case fallback::Kind::kLines: return PipePrim::kLines;
    case fallback::Kind::kPoints: return PipePrim::kPoints;
    default: return PipePrim::kTriangles;
    }
}

} // namespace

bool fallback_needed(const P::State& st, const P::Draw& d) {
    const P::Raster& rs = st.rs;
    const bool tris = tri_prim(d.prim);
    if (tris && rs.cull == abi::PipeCull::kFrontAndBack) return false;
    // user clip planes clip geometrically: a discard on the fp20 clip distance cannot follow the rasterizer's tie
    // rule on edges a polygon shares (piglit gl-1.0-user-clip-all-planes)
    if (rs.clip_mask) return true;
    bool lines = line_prim(d.prim);
    if (tris && (rs.poly_front != abi::PipePolyMode::kFill || rs.poly_back != abi::PipePolyMode::kFill)) {
        // the conversion of the hardware path handles one mode for both faces, unculled
        if (rs.poly_front != rs.poly_back || rs.cull != abi::PipeCull::kNone || (rs.flags & abi::kPipeRsFlatShade)) return true;
        if (rs.poly_front == abi::PipePolyMode::kLine) return (rs.flags & (abi::kPipeRsLineStipple | abi::kPipeRsLineSmooth)) != 0;
    }
    // the hardware clipper gives the new vertex of a clipped line an interpolated colour, also when flat (piglit
    // line-flat-clip-color); smooth lines are quads with their coverage
    return lines && (rs.flags & (abi::kPipeRsLineStipple | abi::kPipeRsFlatShade | abi::kPipeRsLineSmooth));
}

bool fallback_draw(Gr3d& g, const P::State& st, const P::Draw& d, const char** why) {
    ShaderObj* vs = obj(st.vs);
    if (!st.vs_ir || !st.fs_ir) return *why = "fallback IR", false;
    if (!vs->cpu && !(vs->cpu = S::interp::create(*st.vs_ir))) return *why = "out of memory", false;
    const uint32_t f = st.rs.flags;
    const bool unfilled_lines = tri_prim(d.prim) && (st.rs.poly_front == abi::PipePolyMode::kLine || st.rs.poly_back == abi::PipePolyMode::kLine);
    int16_t aa = -1;
    if ((f & abi::kPipeRsLineSmooth) && (line_prim(d.prim) || unfilled_lines) && (aa = free_generic(*st.vs_ir, *st.fs_ir)) < 0)
        return *why = "fallback varyings", false;
    fallback::Params p;
    p.mem = mem_cpu, p.cbuf = cbuf_cpu;
    // draw_pipe_offset.c: two steps of the 16 bit depth buffer per unit
    p.zres = 2.0f / 65535.0f;
    p.line_nudge = 1.0f / 16.0f;
    p.coverage = aa >= 0;
    fallback::Output& out = g.fallback;
    if (!fallback::run(st, d, vs->cpu, p, out)) return *why = "fallback vertices", false;
    if (out.runs.empty()) return true;
    if (!vs->pass && !(vs->pass = make_pass(g, *vs, *st.vs_ir, out.outputs, -1, why))) return false;
    bool quads = false;
    for (const fallback::Run& r : out.runs) quads |= r.kind == fallback::Kind::kAaQuads;
    if (quads && vs->pass_aa_generic != aa) {
        destroy_pass(vs->pass_aa);
        if (!(vs->pass_aa = make_pass(g, *vs, *st.vs_ir, out.outputs, aa, why))) return false;
        vs->pass_aa_generic = aa;
    }

    // the window space vertices with a rasterizer that only fills: culled, converted, offset and stippled
    P::State& ps = g.pass_state;
    ps = st;
    ps.vs_ir = nullptr;
    ps.vb[0] = {};
    ps.vb[0].mem.size = uint64_t{out.stride} * 4u * (out.words.size() / out.stride);
    ps.vb[0].stride = out.stride * 4u;
    ps.edge.on = false;
    ps.rs.clip_mask = 0;
    ps.rs.cull = abi::PipeCull::kNone;
    ps.rs.poly_front = ps.rs.poly_back = abi::PipePolyMode::kFill;
    ps.rs.flags &= ~(abi::kPipeRsLineStipple | abi::kPipeRsLineSmooth | abi::kPipeRsOffsetFill | abi::kPipeRsOffsetLine |
                     abi::kPipeRsOffsetPoint);
    const uint32_t nout = static_cast<uint32_t>(out.outputs.size());
    auto setup = [&](const fallback::Run& r) {
        const bool q = r.kind == fallback::Kind::kAaQuads;
        ps.vs = reinterpret_cast<P::Shader*>(q ? vs->pass_aa : vs->pass);
        ps.nattrib = nout + (q ? 2u : 1u);
        for (uint32_t i = 0; i < ps.nattrib; ++i) ps.attrib[i] = {static_cast<uint8_t>(i), 0, abi::PipeFmt::kR32G32B32A32Float, 16u * i};
        // filled triangles keep their facing for two-sided colour, lines and points have none (their FrontFacing:
        // UNVERIFIED); their flat colours are the provoking vertex's on all vertices already
        const uint32_t keep = abi::kPipeRsTwoSide | abi::kPipeRsFlatShade;
        ps.rs.flags = (ps.rs.flags & ~keep) | (r.kind == fallback::Kind::kTriangles ? f & keep : 0u);
        P::Draw pd;
        pd.prim = run_prim(r.kind), pd.count = r.count;
        return pd;
    };
    // what the hardware path declines is found before anything is drawn
    for (const fallback::Run& r : out.runs) {
        const P::Draw pd = setup(r);
        uint32_t val = 0;
        if (!draw_supported(g, ps, pd, why, val)) return false;
        Variant* v = fs_variant(g, ps, *obj(ps.fs), pd.prim, why, r.kind == fallback::Kind::kAaQuads ? aa : int16_t{-1});
        if (!v) return false;
        if (!v->ok) return *why = v->why ? v->why : "fragment program", false;
    }
    for (const fallback::Run& r : out.runs) {
        const P::Draw pd = setup(r);
        PassVerts pv;
        pv.words = out.words.data() + size_t{r.first} * out.stride, pv.count = r.count, pv.stride = out.stride;
        pv.aaline = r.kind == fallback::Kind::kAaQuads ? aa : int16_t{-1};
        if (!draw(g, ps, pd, why, &pv)) return false;
    }
    return true;
}

void fallback_release(ShaderObj& vs) {
    if (vs.cpu) S::interp::destroy(vs.cpu);
    vs.cpu = nullptr;
    destroy_pass(vs.pass);
    destroy_pass(vs.pass_aa);
    vs.pass_aa_generic = -1;
}

} // namespace fb::tegra::gr3d
