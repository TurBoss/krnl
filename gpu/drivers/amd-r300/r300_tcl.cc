// amd-r300: vertex shaders on the card (r5xx 7): PVS programs of r300_pvs, the vertex fetcher on the draw's vertex
// buffers, the VAP clipper, culling and viewport, and the rasterizer's link to the fragment program
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/amd-r300/r300_tcl.h"
#include "drivers/amd-r300/r300_pvs.h"
#include "common/mem.h"

namespace fb::r300::tcl {

namespace S = gpu::shader;
using abi::PipeFmt;
using abi::PipePrim;

struct Vs {
    pvs::Program p;
    const char* why = nullptr;
    bool ok = false;
};

namespace {

// Depth clamp (GL 4.6 13.7.1): with z 0 the near and far planes clip only what w >= 0 of the side planes does; the
// position goes to the fragment program, which writes its clamped depth
// The position through a temporary: with depth clamp its z 0 and the position copied to kDepthTex; outputs of
// noperspective inputs times its w, which perspective-correct interpolation and the program's 1 / w undo; the point
// size copied to kPsizeTex with psize, rounded to an integer with grid
bool transformed(const S::Module& m, bool depth_clamp, bool psize, bool grid, const gpu::Vec<uint32_t>& linear, S::Module& o, const char*& why) {
    o.stage = m.stage, o.temps = m.temps;
    if (!o.inputs.copy_from(m.inputs) || !o.outputs.copy_from(m.outputs) || !o.cbufs.copy_from(m.cbufs) || !o.samplers.copy_from(m.samplers) ||
        !o.arrays.copy_from(m.arrays) || !o.imm.copy_from(m.imm) || !o.sbufs.copy_from(m.sbufs) || !o.images.copy_from(m.images))
        return why = "out of memory", false;
    uint32_t pos = ~0u, ps = ~0u;
    for (uint32_t i = 0; i < m.outputs.size(); ++i) {
        if (m.outputs[i].sem == S::Sem::kPosition) pos = i;
        if (m.outputs[i].sem == S::Sem::kPointSize && (psize || grid)) ps = i;
    }
    if (pos == ~0u) return why = "vertex transform without a position", false;
    gpu::Vec<uint32_t> tmp, mask; // per output: its temporary (~0u: written directly) and the components written
    if (!tmp.resize(m.outputs.size()) || !mask.resize(m.outputs.size())) return why = "out of memory", false;
    for (uint32_t i = 0; i < tmp.size(); ++i) tmp[i] = ~0u, mask[i] = 0;
    tmp[pos] = o.temp();
    if (ps != ~0u) tmp[ps] = o.temp();
    for (uint32_t l : linear)
        if (l < tmp.size() && l != pos) tmp[l] = o.temp();
    for (const S::Inst& in : m.code) {
        if (in.op == S::Op::kRet) return why = "vertex transform with an early return", false;
        S::Inst c = in;
        if (c.dst.file == S::File::kOutput) {
            if (c.dst.rel != S::kNoRel) return why = "vertex transform with indexed outputs", false;
            if (c.dst.index < tmp.size() && tmp[c.dst.index] != ~0u)
                mask[c.dst.index] |= c.dst.mask, c.dst.file = S::File::kTemp, c.dst.index = tmp[c.dst.index];
        }
        for (S::Src& s : c.src)
            if (s.file == S::File::kOutput && s.index < tmp.size() && tmp[s.index] != ~0u) s.file = S::File::kTemp, s.index = tmp[s.index];
        if (!o.code.push(c)) return why = "out of memory", false;
    }
    auto op = [&](S::Op k, S::Dst d, S::Src a, S::Src b) {
        S::Inst in;
        in.op = k, in.dst = d, in.src[0] = a, in.src[1] = b;
        (void)o.code.push(in);
    };
    const uint32_t t = tmp[pos];
    for (uint32_t i = 0; i < tmp.size(); ++i)
        if (i != pos && i != ps && tmp[i] != ~0u && mask[i]) op(S::Op::kMul, S::odst(i, static_cast<uint8_t>(mask[i])), S::rsrc(tmp[i]), S::rsrc(t, S::swz(3, 3, 3, 3)));
    if (ps != ~0u) {
        if (grid) op(S::Op::kRound, S::rdst(tmp[ps], 1), S::rsrc(tmp[ps]), S::Src{}); // half to even, as tnl and sw_pipe
        op(S::Op::kMov, S::odst(ps, static_cast<uint8_t>(mask[ps])), S::rsrc(tmp[ps]), S::Src{});
        if (psize) op(S::Op::kMov, S::odst(o.output(S::Sem::kTexCoord, kPsizeTex)), S::rsrc(tmp[ps], S::swz(0, 0, 0, 0)), S::Src{});
    }
    if (depth_clamp) {
        const uint32_t zero = o.imm_f(0.0f, 0.0f, 0.0f, 0.0f), copy = o.output(S::Sem::kTexCoord, kDepthTex);
        op(S::Op::kMov, S::odst(pos, 0xb), S::rsrc(t), S::Src{}), op(S::Op::kMov, S::odst(pos, 0x4), S::msrc(zero), S::Src{});
        op(S::Op::kMov, S::odst(copy), S::rsrc(t), S::Src{});
    } else {
        op(S::Op::kMov, S::odst(pos, static_cast<uint8_t>(mask[pos])), S::rsrc(t), S::Src{});
    }
    return (!o.failed() && !tmp.failed()) || (why = "out of memory", false);
}

} // namespace

Vs* create(const S::Module& vs, bool r500, bool wpos, bool depth_clamp, bool psize, bool grid, const gpu::Vec<uint32_t>& linear) {
    Vs* v = usr::make<Vs>();
    if (!v) return v;
    pvs::Options o;
    o.want_wpos = wpos && !depth_clamp; // the copy in kDepthTex serves gl_FragCoord
    S::Module t;
    const bool tr = depth_clamp || psize || grid || !linear.empty();
    if (tr && !transformed(vs, depth_clamp, psize, grid, linear, t, v->why)) return v;
    v->ok = pvs::compile(tr ? t : vs, r500, v->p, v->why, o);
    return v;
}
bool wants_wpos(const fs::Program& f) {
    for (const fs::Input& in : f.inputs)
        if (in.io == fs::kWpos) return true;
    return false;
}
void destroy(Vs* v) {
    if (v) usr::destroy(v);
}
const char* why(const Vs* v) { return !v ? "vertex shader: out of memory" : v->ok ? nullptr : v->why ? v->why : "vertex shader"; }

namespace {

constexpr uint32_t kMaxVerts = 0xffffu, kMaxAosDwords = 127u;

// PROG_STREAM_CNTL data type of a vertex format (r5xx VAP_PROG_STREAM_CNTL DATA_TYPE, SIGNED, NORMALIZE)
struct Fetch {
    uint32_t type = 0, dwords = 0, comps = 0;
    bool sign = false, norm = false;
};
bool fetch_of(PipeFmt f, bool r500, Fetch& o) {
    auto set = [&](uint32_t t, uint32_t dw, uint32_t c, bool s, bool n) { return o = {t, dw, c, s, n}, true; };
    switch (f) {
    case PipeFmt::kR32Float: return set(0, 1, 1, false, false);
    case PipeFmt::kR32G32Float: return set(1, 2, 2, false, false);
    case PipeFmt::kR32G32B32Float: return set(2, 3, 3, false, false);
    case PipeFmt::kR32G32B32A32Float: return set(3, 4, 4, false, false);
    case PipeFmt::kR8G8B8A8Unorm: return set(4, 1, 4, false, true);
    case PipeFmt::kR8G8B8A8Snorm: return set(4, 1, 4, true, true);
    case PipeFmt::kR8G8B8A8Uint: return set(4, 1, 4, false, false);
    case PipeFmt::kR8G8B8A8Sint: return set(4, 1, 4, true, false);
    case PipeFmt::kB8G8R8A8Unorm: return set(5, 1, 4, false, true);
    case PipeFmt::kR16G16Unorm: return set(6, 1, 2, false, true);
    case PipeFmt::kR16G16Snorm: return set(6, 1, 2, true, true);
    case PipeFmt::kR16G16Uint: return set(6, 1, 2, false, false);
    case PipeFmt::kR16G16Sint: return set(6, 1, 2, true, false);
    case PipeFmt::kR16G16B16A16Unorm: return set(7, 2, 4, false, true);
    case PipeFmt::kR16G16B16A16Snorm: return set(7, 2, 4, true, true);
    case PipeFmt::kR16G16B16A16Uint: return set(7, 2, 4, false, false);
    case PipeFmt::kR16G16B16A16Sint: return set(7, 2, 4, true, false);
    case PipeFmt::kR16G16Float: return r500 && set(11, 1, 2, false, false);
    case PipeFmt::kR16G16B16A16Float: return r500 && set(12, 2, 4, false, false);
    default: return false;
    }
}

// An array of the vertex fetcher (VAP_VTX_AOS_ATTR, ADDR) and the element of PROG_STREAM_CNTL reading it
struct Elem {
    Fetch f;
    uint32_t addr = 0, stride = 0; // MC address; dwords
    uint32_t divisor = 0;          // 0: per vertex
    uint64_t room = 0;             // bytes from addr to the end of the buffer
};

struct Draw {
    gpu::Vec<Elem> el;
    uint32_t max_vertex = 0;
};

// The constant attribute value v in the reserved VRAM, the CPU waits for idle before the area starts over
uint32_t constant_attr(R300Dev* d, const uint32_t* v) {
    R300Pipe& g = *d->pipe;
    const uint32_t tail = d->ring_vram_off - kRingOffRel + kAttrOffRel, n = kAttrBytes / 16u;
    volatile uint32_t* a = d->base.pixels + tail / 4u;
    for (uint32_t i = 0; i < g.attr_used; ++i)
        if (a[i * 4] == v[0] && a[i * 4 + 1] == v[1] && a[i * 4 + 2] == v[2] && a[i * 4 + 3] == v[3]) return d->mc_fb_base + tail + i * 16u;
    if (g.attr_used == n) r300_hw_wait_idle(&d->base), g.attr_used = 0;
    const uint32_t i = g.attr_used++;
    for (uint32_t k = 0; k < 4; ++k) a[i * 4 + k] = abi::cpu_to_le32(v[k]);
    return d->mc_fb_base + tail + i * 16u;
}

// The arrays of the PVS inputs; false with why when the fetcher cannot read an attribute
bool elements(R300Dev* d, const pipe::State& st, const Vs& v, Draw& dw, const char*& why, bool place) {
    dw.el.clear();
    const pvs::Program& p = v.p;
    for (uint32_t i = 0; i < p.inputs.size(); ++i) {
        const S::Io& io = st.vs_ir->inputs[p.inputs[i]];
        if (io.sem != S::Sem::kGeneric || io.index >= pipe::kMaxAttribs) return why = "tcl: vertex input", false;
        Elem e;
        const pipe::Attrib* at = nullptr;
        for (uint32_t a = 0; a < st.nattrib && a < pipe::kMaxAttribs; ++a)
            if (st.attrib[a].location == io.index && st.attrib[a].slot < pipe::kMaxVertexBuffers && pipe::fmt_is_vertex(st.attrib[a].fmt)) at = &st.attrib[a];
        if (at) {
            const pipe::VertexBuffer& vb = st.vb[at->slot];
            if (!fetch_of(at->fmt, d->is_r500, e.f)) return why = "tcl: vertex format", false;
            if ((vb.stride | at->offset | vb.mem.vram) & 3u || vb.stride / 4u > kMaxAosDwords) return why = "tcl: vertex buffer alignment", false;
            if (at->offset >= vb.mem.size) return why = "tcl: vertex buffer", false;
            e.addr = d->mc_fb_base + static_cast<uint32_t>(vb.mem.vram) + at->offset, e.stride = vb.stride / 4u;
            e.divisor = vb.divisor, e.room = vb.mem.size - at->offset;
        } else { // the current value: integers of integer inputs as the floats the PVS computes with
            e.f = {3, 4, 4, false, false};
            if (place) {
                uint32_t val[4];
                for (uint32_t k = 0; k < 4; ++k) {
                    val[k] = st.attrib_value[io.index][k];
                    if (p.int_inputs >> i & 1u) val[k] = fm::bits(static_cast<float>(static_cast<int32_t>(val[k])));
                }
                e.addr = constant_attr(d, val);
            }
            e.room = 16;
        }
        if (!dw.el.push(e)) return why = "tcl: out of memory", false;
    }
    if (dw.el.size() == 0) { // the fetcher takes an element: (0, 0, 0, 1) to input 0
        Elem e;
        e.f = {3, 4, 4, false, false}, e.room = 16;
        if (place) {
            const uint32_t val[4] = {0, 0, 0, fm::bits(1.0f)};
            e.addr = constant_attr(d, val);
        }
        if (!dw.el.push(e)) return why = "tcl: out of memory", false;
    }
    return true;
}

// VAP_VF_CNTL PRIM_TYPE, the vertices of the smallest primitive and of the step between packets
// split: quads, quad strips and polygons as triangle lists of the CPU's indices (split_tris)
struct Prim {
    uint32_t vf = 0, min = 0;
    PipePrim split = PipePrim::kPatches;
    bool poly = false;
    bool is_split() const { return split != PipePrim::kPatches; }
};
// Unfilled quads, quad strips and polygons go as VF primitives 13-15, which set the edge flags of their exterior edges
// (r5xx 7.4.3); the GA's LAST picks the fourth vertex of a quad, the first of a polygon (UNVERIFIED, Mesa
// r300_render.c:66-79). For first-vertex flat quads the driver rotates each quad to end on its first vertex
bool prim_of(const pipe::State& st, PipePrim p, Prim& o) {
    const bool fill = st.rs.poly_front == abi::PipePolyMode::kFill && st.rs.poly_back == abi::PipePolyMode::kFill;
    const bool first = st.rs.flags & abi::kPipeRsFlatFirst;
    if (!fill && p == PipePrim::kPolygon) return o = {15, 3, PipePrim::kPatches, true}, true;
    if (!fill && (p == PipePrim::kQuads || p == PipePrim::kQuadStrip))
        return o = first ? Prim{13, 4, p, true} : Prim{p == PipePrim::kQuads ? 13u : 14u, 4, PipePrim::kPatches, true}, true;
    switch (p) {
    case PipePrim::kPoints: return o = {1, 1}, true;
    case PipePrim::kLines: return o = {2, 2}, true;
    case PipePrim::kLineStrip: return o = {3, 2}, true;
    case PipePrim::kLineLoop: return o = {12, 2}, true;
    case PipePrim::kTriangles: return o = {4, 3, PipePrim::kPatches, true}, true;
    case PipePrim::kTriangleFan: return o = {5, 3, PipePrim::kPatches, true}, true;
    case PipePrim::kTriangleStrip: return o = {6, 3, PipePrim::kPatches, true}, true;
    case PipePrim::kQuads: case PipePrim::kQuadStrip: case PipePrim::kPolygon: return o = {4, 3, p, true}, true;
    default: return false;
    }
}

// Triangles of one quad list, quad strip or polygon with the GL provoking vertex where GA_COLOR_CONTROL takes it (GL 4.6
// Table 13.2). Last vertex: quad (a, b, c, d) as (a, b, d), (b, c, d); quad strip quad (a, b, d, c) as (a, b, d),
// (c, a, d); polygon (vi, vi+1, v0). First vertex: fans from a, polygon (v0, vi, vi+1)
bool split_tris(PipePrim p, const uint32_t* ix, uint32_t n, bool first, gpu::Vec<uint32_t>& t) {
    auto tri = [&](uint32_t a, uint32_t b, uint32_t c) { (void)t.push(a), (void)t.push(b), (void)t.push(c); };
    if (p == PipePrim::kQuads)
        for (uint32_t i = 0; i + 3u < n; i += 4) {
            const uint32_t a = ix[i], b = ix[i + 1], c = ix[i + 2], d = ix[i + 3];
            if (first) tri(a, b, c), tri(a, c, d);
            else tri(a, b, d), tri(b, c, d);
        }
    else if (p == PipePrim::kQuadStrip)
        for (uint32_t i = 0; i + 3u < n; i += 2) {
            const uint32_t a = ix[i], b = ix[i + 1], c = ix[i + 2], d = ix[i + 3];
            if (first) tri(a, b, d), tri(a, d, c);
            else tri(a, b, d), tri(c, a, d);
        }
    else
        for (uint32_t i = 1; i + 1u < n; ++i) first ? tri(ix[0], ix[i], ix[i + 1]) : tri(ix[i], ix[i + 1], ix[0]);
    return !t.failed();
}

// Unfilled first-vertex quads and quad strips as a quad list (VF 13) whose quads end on GL's provoking vertex, same edges
bool rotate_quads(PipePrim p, const uint32_t* ix, uint32_t n, gpu::Vec<uint32_t>& q) {
    auto quad = [&](uint32_t a, uint32_t b, uint32_t c, uint32_t d) { (void)q.push(b), (void)q.push(c), (void)q.push(d), (void)q.push(a); };
    if (p == PipePrim::kQuads)
        for (uint32_t i = 0; i + 3u < n; i += 4) quad(ix[i], ix[i + 1], ix[i + 2], ix[i + 3]);
    else
        for (uint32_t i = 0; i + 3u < n; i += 2) quad(ix[i], ix[i + 1], ix[i + 3], ix[i + 2]);
    return !q.failed();
}

// SU_POLY_OFFSET_ENABLE FRONT, BACK from the polygon mode of each face (GL 4.6 14.6.5); points and lines have none
uint32_t offset_enable(const pipe::State& st) {
    auto on = [&](abi::PipePolyMode m) {
        const uint32_t f = st.rs.flags;
        return m == abi::PipePolyMode::kFill ? (f & abi::kPipeRsOffsetFill) != 0 : m == abi::PipePolyMode::kLine ? (f & abi::kPipeRsOffsetLine) != 0
                                                                                                                 : (f & abi::kPipeRsOffsetPoint) != 0;
    };
    return (on(st.rs.poly_front) ? 1u : 0u) | (on(st.rs.poly_back) ? 2u : 0u);
}

// VAP output format. Without two-sided colours the back colours become texture coordinate sets ahead of the others,
// since the setup engine takes colours 2 and 3 on back faces whenever they are present (r5xx 7.1)
struct Out {
    uint32_t fmt0 = 0, fmt1 = 0, shift = 0; // shift: sets ahead of the program's texture coordinates
};
bool out_of(const pvs::Program& p, bool two_side, Out& o, const char*& why) {
    o = {p.out_fmt0, p.out_fmt1, 0};
    const uint32_t front = p.out_fmt0 >> 1 & 3u, back = p.out_fmt0 >> 3 & 3u;
    // the VAP's colours from 0 up (r5xx 7.4.5): two-sided colours need all four
    if (front == 2u || (two_side && back && (front != 3u || back != 3u))) return why = "tcl: colours not from 0 up", false;
    if (!back || two_side) return true;
    uint32_t ntex = 0, nb = static_cast<uint32_t>(__builtin_popcount(back));
    while (ntex < 8 && (p.out_fmt1 >> 3 * ntex & 7u)) ++ntex;
    if (ntex + nb > 8) return why = "tcl: back colours", false;
    o.fmt0 &= ~(3u << 3), o.shift = nb, o.fmt1 = p.out_fmt1 << 3 * nb;
    for (uint32_t k = 0; k < nb; ++k) o.fmt1 |= 4u << 3 * k;
    return true;
}


// GA_POLY_MODE polygon type: points, lines, triangles
uint32_t ptype(abi::PipePolyMode m) { return m == abi::PipePolyMode::kPoint ? 0u : m == abi::PipePolyMode::kLine ? 1u : 2u; }

// Rasterizer slot of each fragment program input from the PVS outputs (r5xx RS_IP, RS_INST; r3xx RS_IP)
// colours 0 and 1 only: back colours replace them on back faces; flat colours per GA_COLOR_CONTROL
// colours 0 and 1 only: back colours replace them on back faces; flat colours per GA_COLOR_CONTROL. The point coordinate
// is the set after the VAP's, stuffed with (S, T) on points (r5xx 10.7.1, 10.7.5)
bool rs_regs(const R300Dev* d, const pipe::State& st, const pvs::Program& p, const Out& o, const Prim& pr, const fs::Program& f, Regs& r,
             const char*& why) {
    uint32_t colors = 0, cptr[2] = {}, comps[8], base[8], total = 0, shade = kGouraud, sets = 0, ps3 = kGouraudPs3, t2c = 0;
    const bool flat_colors = st.rs.flags & abi::kPipeRsFlatShade;
    for (uint32_t c = 0; c < 2; ++c)
        if (o.fmt0 >> (1 + c) & 1u) cptr[c] = colors++;
    for (uint32_t k = 0; k < 8; ++k) {
        comps[k] = o.fmt1 >> 3 * k & 7u, base[k] = total, total += comps[k];
        if (comps[k]) sets = k + 1u;
    }
    int sprite = -1, stipple = -1;
    uint32_t next = sets; // stuffed sets after the VAP's
    r[kGbEnable] = 0u;
    const uint32_t n = f.inputs.size();
    if (n > kRsSlots) return why = "tcl: fragment inputs", false;
    for (uint32_t i = 0; i < n; ++i) {
        const fs::Input& in = f.inputs[i];
        const uint32_t t = in.temp;
        if (in.io == fs::kWpos) { // the clip position the program turns into window coordinates
            uint32_t wt = p.wpos_tex;
            for (uint32_t k = 0; k < 8 && f.depth_clamp; ++k)
                if (p.tex[k].mask && p.tex[k].sem == S::Sem::kTexCoord && p.tex[k].index == kDepthTex) wt = k;
            if (wt == pvs::kNoSlot || (f.depth_clamp && wt == p.wpos_tex)) return why = "tcl: fragment coordinate", false;
            // points and lines carry their vertices' values across their width, not the pixel's position
            if (f.frag_xy && (!pr.poly || st.rs.poly_front != abi::PipePolyMode::kFill || st.rs.poly_back != abi::PipePolyMode::kFill))
                return why = "tcl: fragment coordinate of points and lines", false;
            const uint32_t k = wt + o.shift, b = base[k];
            uint32_t ip = 0;
            for (uint32_t j = 0; j < 4; ++j) ip |= d->is_r500 ? (b + j) << 6 * j : j << (13 + 3 * j);
            r[kRsIp0 + i] = d->is_r500 ? ip : ip | b, r[kRsInst0 + i] = d->is_r500 ? i | 1u << 4 | t << 5 : i | 1u << 3 | t << 6;
            continue;
        }
        if (in.io == fs::kPtSt || in.io == fs::kPtSize) { // a point's stuffed (S, T), the copy of its size
            int tex = -1;
            if (in.io == fs::kPtSt && pr.vf == 1) {
                if (sprite < 0) {
                    if (next == 8) return why = "tcl: point coordinate", false;
                    sprite = static_cast<int>(next), comps[next] = 2, base[next] = total, total += 2;
                    r[kGbEnable] |= kGbPointStuff | kGbTexSt << (kGbTexSourceShift + 2u * next++);
                }
                tex = sprite;
            }
            for (uint32_t k = 0; k + o.shift < 8 && in.io == fs::kPtSize; ++k)
                if (p.tex[k].mask && comps[k + o.shift] && p.tex[k].sem == S::Sem::kTexCoord && p.tex[k].index == kPsizeTex) tex = static_cast<int>(k + o.shift);
            if (tex < 0) return why = "tcl: fragment coordinate of points", false;
            uint32_t ip = 0;
            for (uint32_t j = 0; j < 4; ++j) {
                if (d->is_r500) ip |= (j < comps[tex] ? base[tex] + j : j == 3 ? 63u : 62u) << 6 * j;
                else ip |= (j < comps[tex] ? j : j == 3 ? 5u : 4u) << (13 + 3 * j);
            }
            r[kRsIp0 + i] = d->is_r500 ? ip : ip | base[tex], r[kRsInst0 + i] = d->is_r500 ? i | 1u << 4 | t << 5 : i | 1u << 3 | t << 6;
            continue;
        }
        if (in.io == fs::kFbufXy) { // R500: the pixel position (UNVERIFIED: integer, from the top left)
            r[kRsIp0 + i] = 0u, r[kRsInst0 + i] = i << 12 | kRsColFbuf | t << 18;
            continue;
        }
        if (in.io == fs::kStipple) { // the GA's (S, T, 1) of lines, T counting the stipple (r5xx 10.7.3)
            if (stipple < 0) {
                if (next == 8) return why = "tcl: line stipple", false;
                stipple = static_cast<int>(next), comps[next] = 3, base[next] = total, total += 3;
                r[kGbEnable] |= kGbLineStuff | kGbTexStr << (kGbTexSourceShift + 2u * next++);
            }
            const uint32_t b = base[stipple];
            uint32_t ip = 0;
            for (uint32_t j = 0; j < 4; ++j) ip |= d->is_r500 ? (j < 3 ? b + j : 63u) << 6 * j : (j < 3 ? j : 5u) << (13 + 3 * j);
            r[kRsIp0 + i] = d->is_r500 ? ip : ip | b, r[kRsInst0 + i] = d->is_r500 ? i | 1u << 4 | t << 5 : i | 1u << 3 | t << 6;
            continue;
        }
        const bool clip = in.io == fs::kClip0 || in.io == fs::kClip0 + 1;
        const S::Io io = clip ? S::Io{S::Sem::kClipDist, static_cast<uint8_t>(in.io - fs::kClip0)} : st.fs_ir->inputs[in.io];
        if (io.sample) return why = "tcl: fragment input", false;
        int color = -1, tex = -1;
        if (io.sem == S::Sem::kPointCoord && pr.vf == 1) { // outside points zeros, as GL leaves it undefined
            if (sprite < 0) {
                if (next == 8) return why = "tcl: point coordinate", false;
                sprite = static_cast<int>(next), comps[next] = 2, base[next] = total, total += 2;
                r[kGbEnable] |= kGbPointStuff | kGbTexSt << (kGbTexSourceShift + 2u * next++);
            }
            tex = sprite;
        }
        if (io.sem == S::Sem::kColor && io.index < 2 && p.color[io.index].mask && (o.fmt0 >> (1 + io.index) & 1u)) color = io.index;
        for (uint32_t k = 0; k + o.shift < 8 && color < 0 && tex < 0; ++k)
            if (p.tex[k].mask && comps[k + o.shift] && p.tex[k].sem == io.sem && p.tex[k].index == io.index) tex = static_cast<int>(k + o.shift);
        const bool flat = io.interp == S::Interp::kFlat || (flat_colors && io.sem == S::Sem::kColor);
        // R5xx flat texture vectors: the GA's shading and the clipper's (r5xx 7.4.16); R3xx/R4xx flat colours only
        if (flat && color < 0 && tex >= 0 && !d->is_r500) return why = "tcl: flat input outside the colours", false;
        if (flat && color < 0 && tex >= 0) ps3 = (ps3 & ~(3u << 2 * tex)) | 1u << 2 * tex, t2c |= kTexFlatFunc << 4 * tex;
        if (flat && color >= 0) // the field of the rasterized colour, of the VAP's and of its back colour, UNVERIFIED which one counts
            for (uint32_t c = 0; c < 4; ++c)
                if (c == cptr[color] || c == static_cast<uint32_t>(color) || c == color + 2u) shade = (shade & ~(15u << 4 * c)) | 5u << 4 * c;
        uint32_t ip = 0, inst = 0;
        if (color >= 0) {
            ip = d->is_r500 ? cptr[color] << 24 : cptr[color] << 6; // COL_FMT 0: R, G, B, A
            inst = d->is_r500 ? i << 12 | 1u << 16 | t << 18 : i << 11 | 1u << 14 | t << 17;
        } else { // a texture coordinate slot, components it has not as 0, 0, 0, 1; none written by the shader: zeros
            const uint32_t nc = tex >= 0 ? comps[tex] : 0u, b = tex >= 0 ? base[tex] : 0u;
            for (uint32_t j = 0; j < 4; ++j) {
                if (d->is_r500) ip |= (j < nc ? b + j : j == 3 && tex >= 0 ? 63u : 62u) << 6 * j;
                else ip |= (j < nc ? j : j == 3 && tex >= 0 ? 5u : 4u) << (13 + 3 * j);
            }
            if (!d->is_r500) ip |= b;
            inst = d->is_r500 ? i | 1u << 4 | t << 5 : i | 1u << 3 | t << 6;
        }
        r[kRsIp0 + i] = ip, r[kRsInst0 + i] = inst;
    }
    // the first or the last vertex; GL's first of a fan triangle is its second (GL 4.6 Table 13.2)
    const bool first = st.rs.flags & abi::kPipeRsFlatFirst;
    const uint32_t prov = pr.vf >= 13u || !first ? 3u : pr.vf == 5u ? 1u : 0u;
    r[kGaColorCntl] = shade | prov << kGaProvokingShift, r[kGaColorPs3] = ps3, r[kTexToColor] = t2c;
    // corners: V0 lower left (largest y) S0, T0; V2 upper right S1, T1; the point coordinate's t from the top or bottom
    const bool lower = st.rs.flags & abi::kPipeRsPointSpriteLowerLeft;
    r[kGaPointS0] = 0u, r[kGaPointS0 + 1] = fm::bits(lower ? 0.0f : 1.0f), r[kGaPointS0 + 2] = fm::bits(1.0f), r[kGaPointS0 + 3] = fm::bits(lower ? 1.0f : 0.0f);
    // stipple T = accumulated subpixels * scale: pattern positions / 16, from 0 on each line (independent lines only: in
    // strips GL counts the fragments of the segments before, the GA their exact length)
    const float fac = static_cast<float>(st.rs.line_factor ? st.rs.line_factor : 1u);
    r[kGaLineStipple] = stipple < 0 ? 0u : (fm::bits(1.0f / (16.0f * kSubpixels * fac)) & ~3u) | kGaStippleResetLine;
    r[kRsCount] = rs_count(total, colors);
    r[kRsInstCount] = n ? n - 1u : 0u;
    return true;
}

void vap_regs(const R300Dev* d, const pipe::State& st, const pvs::Program& p, const Out& o, const Draw& dw, const fs::Program& f, Regs& r) {
    const uint32_t fpus = d->chip->vert_fpus;
    const bool halfz = st.rs.flags & abi::kPipeRsClipHalfZ;
    r[kVapCntl] = vap_cntl(p.vap_cntl_slots, p.vap_cntl_cntlrs, fpus, 12) | (halfz ? kVapDxClipSpace : 0u); // 12: Mesa r300_emit.c:1259, UNVERIFIED
    r[kVapStatus] = 0u, r[kVteCntl] = kVteViewport | kVteW0Fmt, r[kClipCntl] = 0u;
    // FACE 1: a negative cross product in window space is front (r5xx SU_CULL_MODE), the pipe's counter-clockwise
    const abi::PipeCull c = st.rs.cull;
    r[kCullMode] = (c == abi::PipeCull::kFront || c == abi::PipeCull::kFrontAndBack ? 1u : 0u) |
                   (c == abi::PipeCull::kBack || c == abi::PipeCull::kFrontAndBack ? 2u : 0u) | (st.rs.flags & abi::kPipeRsFrontCcw ? 4u : 0u);
    const pipe::Viewport& vp = st.vp;
    const float sx = vp.w * 0.5f, sy = vp.h * 0.5f;
    const float sz = halfz ? vp.zfar - vp.znear : (vp.zfar - vp.znear) * 0.5f, tz = halfz ? vp.znear : (vp.zfar + vp.znear) * 0.5f;
    const float vport[6] = {sx, vp.x + sx, sy, vp.y + sy, sz, tz};
    for (uint32_t i = 0; i < 6; ++i) r[kVport0 + i] = fm::bits(vport[i]);
    r[kVtxSize] = 0u;
    r[kVtxStateCntl] = 0x5555u; // as Mesa r300_state_derived.c:331, UNVERIFIED
    uint32_t assm = 1u | ((o.fmt0 >> 1 & 15u) ? 4u : 0u);
    for (uint32_t k = 0; k < 8; ++k) assm |= (o.fmt1 >> 3 * k & 7u) ? 1u << (10 + k) : 0u;
    r[kVsmVtxAssm] = assm; // VAP_VSM_VTX_ASSM of the outputs as Mesa r300_state_derived.c:334-397, UNVERIFIED
    r[kOutVtxFmt0] = o.fmt0, r[kOutVtxFmt1] = o.fmt1;
    // points and lines in subpixels (GB_TILE_CONFIG SUBPIXEL): half sizes; aliased widths rounded (GL 2.1 3.4.2)
    const uint32_t hp = static_cast<uint32_t>(point_width(st.rs.flags, st.rs.point_size) * (kSubpixels / 2u) + 0.5f);
    const uint32_t lo = kSubpixels / 2u, hi = static_cast<uint32_t>(kMaxPointSize) * (kSubpixels / 2u);
    r[kGaPointSize] = hp | hp << 16;
    r[kGaPointMinmax] = p.psize && (st.rs.flags & abi::kPipeRsProgPointSize) ? lo | hi << 16 : hp | hp << 16;
    const float lw = fm::clamp(fm::round_even(st.rs.line_width), 1.0f, kMaxPointSize);
    r[kGaLineCntl] = static_cast<uint32_t>(lw) * (kSubpixels / 2u) | kGaLineEndSquare;
    if (!(st.rs.flags & abi::kPipeRsPointSprite)) {
        const uint32_t er = st.rs.flags & abi::kPipeRsWindowLowerLeft ? kEdgePointGridLower : kEdgePointGrid;
        r[kScEdgeRule] = (kEdgeRules & ~(31u << kEdgePointShift)) | er << kEdgePointShift;
    }
    const abi::PipePolyMode pf = st.rs.poly_front, pb = st.rs.poly_back;
    r[kGaPolyMode] = pf != abi::PipePolyMode::kFill || pb != abi::PipePolyMode::kFill ? kGaPolyDual | ptype(pf) << 4 | ptype(pb) << 7 : 0u;
    // offset in the SU's 0..2^24-1 depth after the slope per subpixel (SU_POLY_OFFSET_*); a unit is two depth steps
    // (r of GL 4.6 14.6.5, as the software pipe and Mesa r300_state.c:1636-1650)
    r[kSuOffsetEnable] = st.zs.valid() && !f.offset ? offset_enable(st) : 0u;
    const float res = 2.0f * 16777215.0f / (st.zs.fmt == PipeFmt::kZ16Unorm ? 65536.0f : 16777216.0f);
    const uint32_t scale = fm::bits(st.rs.offset_factor * static_cast<float>(kSubpixels)), units = fm::bits(st.rs.offset_units * res);
    r[kSuOffset0] = r[kSuOffset0 + 2] = scale, r[kSuOffset0 + 1] = r[kSuOffset0 + 3] = units;
    for (uint32_t i = 0; i < 8; ++i) r[kPsc0 + i] = 0u, r[kPscExt0 + i] = 0u;
    const uint32_t n = dw.el.size();
    for (uint32_t i = 0; i < n; ++i) {
        const Fetch& f = dw.el[i].f;
        const uint32_t e = psc(f.type, p.inputs.size() ? i : 0u, i + 1u == n) | (f.sign ? 1u << 14 : 0u) | (f.norm ? 1u << 15 : 0u);
        uint32_t ext = 15u << 12; // all four written, missing components 0, 0, 0, 1
        for (uint32_t j = 0; j < 4; ++j) ext |= (j < f.comps ? j : j == 3 ? 5u : 4u) << 3 * j;
        r[kPsc0 + i / 2u] |= e << (i & 1u ? 16 : 0);
        r[kPscExt0 + i / 2u] |= ext << (i & 1u ? 16 : 0);
    }
}

// Packets of the code and of the constants, each behind a flush of the PVS (r5xx 7.4.11)
bool streams(const R300Dev* d, const pipe::State& st, const pvs::Program& p, R300Pipe& g) {
    gpu::Vec<uint32_t>& c = g.pvs_code;
    c.clear();
    auto put = [](gpu::Vec<uint32_t>& u, uint32_t w) { (void)u.push(w); };
    auto reg = [&](gpu::Vec<uint32_t>& u, uintptr_t a, uint32_t v) { put(u, pm4_type0(static_cast<uint32_t>(a), 1u)), put(u, v); };
    reg(c, kRegVapPvsStateFlush, 0u);
    reg(c, kRegVapPvsCodeCntl0, p.code_cntl0), reg(c, kRegVapPvsCodeCntl1, p.code_cntl1);
    reg(c, kRegVapPvsVectorIndx, 0u);
    put(c, pm4_type0(kRegVapPvsVectorData128, p.code.size()) | 1u << 15);
    for (uint32_t w : p.code) put(c, w);
    reg(c, kRegVapPvsFlowCntlOpc, p.fc_opc);
    if (d->is_r500) {
        put(c, pm4_type0(kRegVapPvsFlowAddrsLw0, 2u * pvs::kFcOps));
        for (uint32_t i = 0; i < pvs::kFcOps; ++i) put(c, p.fc_addr[i]), put(c, p.fc_uw[i]);
    } else {
        put(c, pm4_type0(kRegVapPvsFlowAddrs0, pvs::kFcOps));
        for (uint32_t i = 0; i < pvs::kFcOps; ++i) put(c, p.fc_addr[i]);
    }
    put(c, pm4_type0(kRegVapPvsFlowLoopIndex0, pvs::kFcOps));
    for (uint32_t i = 0; i < pvs::kFcOps; ++i) put(c, p.fc_loop_index[i]);
    gpu::Vec<uint32_t>& k = g.pvs_const;
    k.clear();
    const uint32_t n = p.consts.size();
    reg(k, kRegVapPvsStateFlush, 0u);
    reg(k, kRegVapPvsConstCntl, (n ? n - 1u : 0u) << 16); // PVS_CONST_BASE_OFFSET 0, PVS_MAX_CONST_ADDR
    if (n) {
        reg(k, kRegVapPvsVectorIndx, d->is_r500 ? kPvsConstR500 : kPvsConstR300);
        put(k, pm4_type0(kRegVapPvsVectorData128, 4u * n) | 1u << 15);
    }
    for (const pvs::Const& q : p.consts) {
        uint32_t v[4] = {q.value[0], q.value[1], q.value[2], q.value[3]};
        if (!q.imm) {
            uint32_t bytes = 0;
            const pipe::CBuf& cb = st.cb[0][q.buf < pipe::kMaxCbufs ? q.buf : 0];
            const uint8_t* b = nullptr;
            if (q.buf < pipe::kMaxCbufs) {
                bytes = cb.bytes;
                b = cb.cpu;
                if (!b && cb.mem.size) {
                    if (!bytes || bytes > cb.mem.size) bytes = static_cast<uint32_t>(cb.mem.size);
                    b = reinterpret_cast<const uint8_t*>(const_cast<const uint32_t*>(d->base.pixels)) + cb.mem.vram;
                }
            }
            for (uint32_t j = 0; j < 4; ++j) {
                const uint64_t at = uint64_t{q.vec4} * 16u + j * 4u;
                v[j] = b && at + 4u <= bytes ? abi::rd_le32(b + at) : 0u;
                if (q.to_float >> j & 1u) v[j] = fm::bits(static_cast<float>(static_cast<int32_t>(v[j])));
            }
        }
        for (uint32_t w : v) put(k, w);
    }
    return !c.failed() && !k.failed();
}

void send(R300Dev* d, gpu::Vec<uint32_t>& u, gpu::Vec<uint32_t>& loaded) {
    if (loaded.size() == u.size() && !__builtin_memcmp(loaded.data(), u.data(), u.size() * sizeof(uint32_t))) return;
    r300_cp_reserve(d, static_cast<uint32_t>(u.size()));
    for (uint32_t w : u) r300_cp_push(d, w);
    if (!loaded.copy_from(u)) loaded.clear();
}

// 3D_LOAD_VBPNTR of the arrays for instance `inst`, vertex `first` at the array starts (GL 4.6 10.5)
void load_arrays(R300Dev* d, const Draw& dw, uint32_t first, uint32_t inst, uint32_t base_inst) {
    const uint32_t n = dw.el.size();
    r300_cp_reserve(d, 2u + (n + 1u) / 2u * 3u);
    r300_cp_push(d, pm4_type3(kPm4LoadVbpntr, 1u + n / 2u * 3u + (n & 1u) * 2u));
    r300_cp_push(d, n);
    for (uint32_t i = 0; i < n; i += 2) {
        uint32_t attr = 0, addr[2] = {};
        for (uint32_t k = 0; k < 2 && i + k < n; ++k) {
            const Elem& e = dw.el[i + k];
            const uint32_t elem = e.divisor ? base_inst + inst / e.divisor : first, stride = e.divisor ? 0u : e.stride;
            attr |= (e.f.dwords | stride << 8) << 16 * k, addr[k] = e.addr + elem * e.stride * 4u;
        }
        r300_cp_push(d, attr), r300_cp_push(d, addr[0]);
        if (i + 1u < n) r300_cp_push(d, addr[1]);
    }
}

void index_range(R300Dev* d, uint32_t max) {
    r300_emit_reg(d, kRegVapVfMaxVtxIndx, max), r300_emit_reg(d, kRegVapVfMinVtxIndx, 0u);
}

// Indices of one primitive in packets of at most `per` indices: lists in whole primitives, strips overlapping, fans
// again from their first index, loops as a strip and the closing line
void send_indices(R300Dev* d, const Prim& pr, const uint32_t* ix, uint32_t n, bool wide) {
    const uint32_t per = wide ? 16380u : 32760u; // multiples of 6: whole points, lines and triangles, strips in step
    auto packet = [&](uint32_t vf, const uint32_t* a, uint32_t na, uint32_t head) { // head: a fan's first index ahead of a
        const uint32_t k = na + (head != ~0u ? 1u : 0u), dws = wide ? k : (k + 1u) / 2u;
        r300_cp_reserve(d, 2u + dws);
        r300_cp_push(d, pm4_type3(kPm4DrawIndx2, 1u + dws));
        r300_cp_push(d, vf | kVfWalkIndices | (wide ? kVfIndex32 : 0u) | k << 16);
        uint32_t half = 0, have = 0;
        auto out = [&](uint32_t v) {
            if (wide) return r300_cp_push(d, v);
            half |= (v & 0xffffu) << 16 * have;
            if (++have == 2) r300_cp_push(d, half), half = 0, have = 0;
        };
        if (head != ~0u) out(head);
        for (uint32_t i = 0; i < na; ++i) out(a[i]);
        if (have) r300_cp_push(d, half);
    };
    const bool whole = pr.vf == 1 || pr.vf == 2 || pr.vf == 4 || pr.vf == 13; // lists: an incomplete last primitive is not drawn
    if (whole) n = n / pr.min * pr.min;
    if (pr.vf == 14) n &= ~1u;
    if (n <= per) return packet(pr.vf, ix, n, ~0u);
    switch (pr.vf) {
    case 3: case 12: // line strips and loops
        for (uint32_t at = 0; at + 1u < n; at += per - 1u) packet(3, ix + at, n - at < per ? n - at : per, ~0u);
        if (pr.vf == 12) {
            const uint32_t close[2] = {ix[n - 1u], ix[0]};
            packet(2, close, 2, ~0u);
        }
        break;
    case 14:
    case 6: // even steps keep the winding
        for (uint32_t at = 0; at + 2u < n; at += per - 2u) packet(pr.vf, ix + at, n - at < per ? n - at : per, ~0u);
        break;
    case 5:
        for (uint32_t at = 1; at + 1u < n; at += per - 2u) packet(5, ix + at, n - at < per - 1u ? n - at : per - 1u, ix[0]);
        break;
    default:
        for (uint32_t at = 0; at + pr.min <= n; at += per) packet(pr.vf, ix + at, n - at < per ? (n - at) / pr.min * pr.min : per, ~0u);
    }
}

} // namespace

bool usable(const R300Dev* d, const pipe::State& st, const pipe::Draw& dr, const Vs* v, const fs::Program& f, const char*& why) {
    Prim pr;
    Out o;
    if (!d->chip->vert_fpus) return why = "tcl: no vertex engines", false;
    if (!v || !v->ok) return why = tcl::why(v), false;
    if (!prim_of(st, dr.prim, pr)) return why = "tcl: primitive", false;
    if (pr.vf == 15 && dr.count > 16380u) return why = "tcl: polygon beyond one packet", false;
    // depth clamp in the fragment program, whose depth output leaves out the SU's offset
    const bool clamp = st.rs.flags & abi::kPipeRsDepthClamp;
    if (f.depth_clamp != clamp || (clamp && offset_enable(st) && !f.offset)) return why = "tcl: depth clamp", false;
    // stipples the fragment program takes: polygon stipple of filled faces, line stipple of lines
    const bool fills = pr.poly && (st.rs.poly_front == abi::PipePolyMode::kFill || st.rs.poly_back == abi::PipePolyMode::kFill);
    // the GA restarts the stipple per segment or packet, GL per polygon outline (GL 2.1 3.5.4)
    const bool edges = pr.poly && (st.rs.poly_front == abi::PipePolyMode::kLine || st.rs.poly_back == abi::PipePolyMode::kLine);
    if ((st.rs.flags & abi::kPipeRsPolyStipple) && fills && f.stipple != fs::kStipplePoly) return why = "tcl: polygon stipple", false;
    if ((st.rs.flags & abi::kPipeRsLineStipple) && edges) return why = "tcl: stipple of polygon edges", false;
    if ((st.rs.flags & abi::kPipeRsLineStipple) && !pr.poly && pr.vf != 1 && f.stipple != fs::kStippleLine) return why = "tcl: line stipple", false;
    if (offset_enable(st) && st.rs.offset_clamp != 0.0f && !f.offset) return why = "tcl: offset clamp", false;
    // the facing of each primitive for the stencil reference (face_refs) only after the vertex stage
    const pipe::Stencil &sf = st.ds.front, &sb = st.ds.back;
    if (!d->is_r500 && pr.poly && st.ds.stencil && (sf.ref != sb.ref || sf.mask != sb.mask || sf.writemask != sb.writemask))
        return why = "tcl: stencil reference per face", false;
    if (st.rs.clip_mask > 0xffu || f.clip != st.rs.clip_mask) return why = "tcl: clip distances", false;
    if (dr.indexed && st.ib.index_bytes != 1 && st.ib.index_bytes != 2 && st.ib.index_bytes != 4) return why = "tcl: indices", false;
    if (!out_of(v->p, st.rs.flags & abi::kPipeRsTwoSide, o, why)) return false;
    Regs r;
    if (!rs_regs(d, st, v->p, o, pr, f, r, why)) return false;
    Draw dw;
    return elements(const_cast<R300Dev*>(d), st, *v, dw, why, false);
}

bool draw(R300Dev* d, const pipe::State& st, const pipe::Draw& dr, const Vs& v, const fs::Program& f, const Regs& base) {
    R300Pipe& g = *d->pipe;
    Regs r = base;
    const char* why = nullptr;
    Draw dw;
    Prim pr;
    Out o;
    if (!prim_of(st, dr.prim, pr) || !out_of(v.p, st.rs.flags & abi::kPipeRsTwoSide, o, why)) return false;
    if (!elements(d, st, v, dw, why, true) || !rs_regs(d, st, v.p, o, pr, f, r, why)) return false;
    vap_regs(d, st, v.p, o, dw, f, r);
    // the indices: of the index buffer with the base vertex, restarts as primitives of their own
    gpu::Vec<uint32_t>& ix = g.indices;
    ix.clear();
    uint32_t max = 0;
    const bool list = !dr.indexed && dr.count <= kMaxVerts && !pr.is_split();
    const uint32_t count = pr.vf == 1 || pr.vf == 2 || pr.vf == 4 || pr.vf == 13 ? dr.count / pr.min * pr.min : pr.vf == 14 ? dr.count & ~1u : dr.count;
    if (!dr.indexed && count < pr.min) return true;
    if (list) {
        max = count - 1u;
    } else {
        const uint8_t* ib = dr.indexed && st.ib.mem.size ? reinterpret_cast<const uint8_t*>(const_cast<const uint32_t*>(d->base.pixels)) + st.ib.mem.vram : nullptr;
        const uint32_t b = st.ib.index_bytes;
        if (!ix.reserve(dr.count)) return false;
        for (uint32_t i = 0; i < dr.count; ++i) {
            uint32_t x = dr.first + i;
            if (dr.indexed) {
                const uint64_t at = (uint64_t{dr.first} + i) * b;
                x = ib && at + b <= st.ib.mem.size ? (b == 1 ? ib[at] : b == 2 ? abi::rd_le16(ib + at) : abi::rd_le32(ib + at)) : 0u;
                if (st.ib.restart && x == st.ib.restart_index) {
                    (void)ix.push(~0u);
                    continue;
                }
                x += static_cast<uint32_t>(dr.base_vertex);
            }
            (void)ix.push(x), max = x > max ? x : max;
        }
        if (ix.failed()) return false;
    }
    g.tris.clear();
    for (uint32_t at = 0, end; pr.is_split() && at < ix.size(); at = end + 1u) {
        for (end = at; end < ix.size() && ix[end] != ~0u;) ++end;
        const bool first = st.rs.flags & abi::kPipeRsFlatFirst;
        if (!(pr.vf == 13 ? rotate_quads(pr.split, ix.data() + at, end - at, g.tris) : split_tris(pr.split, ix.data() + at, end - at, first, g.tris)))
            return false;
        if (end < ix.size() && !g.tris.push(~0u)) return false;
    }
    const gpu::Vec<uint32_t>& sent = pr.is_split() ? g.tris : ix;
    // vertices past a buffer's end take the CPU's vertex stage
    const uint32_t first = list ? dr.first : 0u, top = first + max;
    for (const Elem& e : dw.el) {
        const uint64_t last = e.divisor ? (uint64_t{dr.base_instance} + (dr.instances ? dr.instances - 1u : 0u) / e.divisor) : uint64_t{top};
        if ((e.stride ? last * e.stride * 4u : 0u) + e.f.dwords * 4u > e.room) return false;
    }
    if (!streams(d, st, v.p, g)) return false;
    send_state(d, r, st.count_samples);
    send(d, g.pvs_code, g.pvs_code_loaded);
    send(d, g.pvs_const, g.pvs_const_loaded);
    const bool wide = max > 0xffffu;
    for (uint32_t inst = 0; inst < dr.instances; ++inst) {
        load_arrays(d, dw, first, inst, dr.base_instance);
        index_range(d, max);
        if (list) {
            r300_cp_reserve(d, 2u);
            r300_cp_push(d, pm4_type3(kPm4DrawVbuf2, 1u));
            r300_cp_push(d, pr.vf | kVfWalkList | count << 16);
            continue;
        }
        uint32_t at = 0;
        while (at < sent.size()) {
            uint32_t end = at;
            while (end < sent.size() && sent[end] != ~0u) ++end;
            if (end - at >= pr.min) send_indices(d, pr, sent.data() + at, end - at, wide);
            at = end + 1u;
        }
    }
    d->cp_3d_dirty = true;
    return true;
}

} // namespace fb::r300::tcl
