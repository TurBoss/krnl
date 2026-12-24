// Apple AGX geometry shaders on the compute path
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/apple-agx/gs.h"

namespace fb::apple_agx::gs {

namespace sh = gpu::shader;
using sh::File;
using sh::Op;
using sh::msrc;
using sh::rdst;
using sh::rsrc;
using sh::swz_rep;
using Src = sh::Src;

namespace {

struct Builder {
    sh::Module& m;
    Src x(uint32_t t, uint8_t c) const { return rsrc(t, swz_rep(c)); }
    Src imm(uint32_t v) { return msrc(m.imm_u(v, v, v, v)); }
    void op(Op o, uint32_t d, uint8_t c, const Src& a, const Src& b = {}) { m.emit(o, rdst(d, static_cast<uint8_t>(1u << c)), a, b); }
    // dst = a * k + b in component c
    void mad(uint32_t d, uint8_t c, const Src& a, uint32_t k, const Src& b) {
        op(Op::kIMul, d, c, a, imm(k));
        op(Op::kIAdd, d, c, x(d, c), b);
    }
    void load(uint32_t d, uint8_t mask, const Src& addr, uint8_t unit) {
        sh::Inst& i = m.emit(Op::kLdG, rdst(d, mask), addr);
        i.unit = unit;
    }
    void store(const Src& addr, const Src& v, uint8_t mask, uint8_t unit) {
        sh::Dst d;
        d.mask = mask;
        m.emit(Op::kStG, d, addr, v).unit = unit;
    }
    void if_(const Src& c) { m.emit(Op::kIf, {}, c); }
    void end() { m.emit(Op::kEndIf); }
};

} // namespace

const char* lower(const sh::Module& gs, sh::Module& cs, sh::Module& vs, Layout& l) {
    if (gs.stage != sh::Stage::kGeometry) return "not a geometry shader";
    if (sh::vertex_streams(gs) > 1) return "geometry shader vertex streams";
    if (!gs.gs_max_vertices || gs.gs_invocations < 1) return "geometry shader limits";
    l = Layout{};
    l.nout = static_cast<uint32_t>(gs.outputs.size()), l.vpp = sh::gs_prim_vertices(gs.gs_in);
    l.inv = gs.gs_invocations, l.maxv = gs.gs_max_vertices, l.out = gs.gs_out;
    // inputs: buffer slot of each varying, the primitive and invocation ids from the thread; outputs (written and
    // read without relative indices, ir.cc dst_ok) become temps
    uint32_t slot[sh::kMaxIo];
    uint32_t pid = sh::kNoRel, iid = sh::kNoRel;
    if (gs.inputs.size() > sh::kMaxIo) return "geometry shader inputs";
    for (uint32_t i = 0; i < gs.inputs.size(); ++i) {
        const sh::Io& io = gs.inputs[i];
        slot[i] = sh::kNoRel;
        if (io.sem == sh::Sem::kPrimitiveId) pid = i;
        else if (io.sem == sh::Sem::kInvocationId) iid = i;
        else if (sh::prim_input(io.sem)) return "geometry shader input";
        else if (!l.in.push(io)) return "out of memory";
        else slot[i] = l.nin++;
    }
    if (!cs.copy_header(gs)) return "out of memory";
    cs.code.clear(), cs.inputs.clear(), cs.outputs.clear();
    cs.stage = sh::Stage::kCompute;
    cs.local_size[0] = kGroup, cs.local_size[1] = cs.local_size[2] = 1;
    cs.sbuf(kBinding, true);
    Builder b{cs};
    const uint32_t gid = cs.input(sh::Sem::kGlobalId, 0);
    const uint32_t out = cs.temp(l.nout ? l.nout : 1);
    // prm: prims, threads, in_off, vtx_off; q: idx_off, p, q, t; a: input base, vertex base, index base, slot base
    // st: emitted, index entries, strip open; c: scratch; ld: loads of up to three sources; ids: p and q replicated
    const uint32_t prm = cs.temp(), q = cs.temp(), a = cs.temp(), st = cs.temp(), c = cs.temp(), ld = cs.temp(3);
    const uint32_t ids = cs.temp(2);
    const Src g_x = sh::isrc(gid, swz_rep(0)), g_y = sh::isrc(gid, swz_rep(1));
    b.load(prm, 0xf, b.imm(0), kBinding);
    b.load(q, 0x1, b.imm(16), kBinding);
    b.op(Op::kUGe, c, 0, g_x, b.x(prm, 1));
    b.if_(b.x(c, 0));
    cs.emit(Op::kRet);
    b.end();
    if (l.inv > 1) {
        b.op(Op::kUDiv, q, 1, g_x, b.imm(l.inv));
        b.op(Op::kUMod, q, 2, g_x, b.imm(l.inv));
    } else {
        b.op(Op::kMov, q, 1, g_x);
        b.op(Op::kMov, q, 2, b.imm(0));
    }
    b.op(Op::kIMul, q, 3, g_y, b.x(prm, 1));
    b.op(Op::kIAdd, q, 3, b.x(q, 3), g_x);
    // a.x = ((i P + p) vpp nin) 16 + in_off
    b.op(Op::kIMul, a, 0, g_y, b.x(prm, 0));
    b.op(Op::kIAdd, a, 0, b.x(a, 0), b.x(q, 1));
    b.mad(a, 0, b.x(a, 0), l.vpp * l.nin * 16, b.x(prm, 2));
    b.op(Op::kIMul, a, 3, b.x(q, 3), b.imm(l.maxv));
    b.mad(a, 1, b.x(a, 3), l.nout * 16, b.x(prm, 3));
    b.mad(a, 2, b.x(q, 3), index_slots(l) * 4, b.x(q, 0));
    b.op(Op::kMov, ids, 0, b.x(q, 1));
    cs.code.back().dst.mask = 0xf;
    b.op(Op::kMov, ids + 1, 0, b.x(q, 2));
    cs.code.back().dst.mask = 0xf;
    // zero the index region
    b.op(Op::kMov, c, 1, b.x(a, 2));
    b.op(Op::kIAdd, c, 2, b.x(a, 2), b.imm(index_slots(l) * 4));
    cs.emit(Op::kLoop);
    b.op(Op::kUGe, c, 0, b.x(c, 1), b.x(c, 2));
    b.if_(b.x(c, 0));
    cs.emit(Op::kBreak);
    b.end();
    b.store(b.x(c, 1), b.imm(0), 0xf, kBinding);
    b.op(Op::kIAdd, c, 1, b.x(c, 1), b.imm(16));
    cs.emit(Op::kEndLoop);
    cs.emit(Op::kMov, rdst(st, 0x7), b.imm(0));

    const bool strips = l.out != sh::GsPrim::kPoints;
    for (const sh::Inst& in : gs.code) {
        if (in.op == Op::kEmit) {
            b.op(Op::kULt, c, 0, b.x(st, 0), b.imm(l.maxv));
            b.if_(b.x(c, 0));
            b.op(Op::kIAdd, c, 1, b.x(a, 3), b.x(st, 0)); // slot
            b.mad(c, 2, b.x(st, 0), l.nout * 16, b.x(a, 1));
            for (uint32_t o = 0; o < l.nout; ++o) {
                b.op(Op::kIAdd, c, 3, b.x(c, 2), b.imm(o * 16));
                b.store(b.x(c, 3), rsrc(out + o), 0xf, kBinding);
            }
            b.mad(c, 3, b.x(st, 1), 4, b.x(a, 2));
            b.op(Op::kIAdd, c, 1, b.x(c, 1), b.imm(1));
            b.store(b.x(c, 3), b.x(c, 1), 0x1, kBinding);
            b.op(Op::kIAdd, st, 0, b.x(st, 0), b.imm(1));
            b.op(Op::kIAdd, st, 1, b.x(st, 1), b.imm(1));
            b.op(Op::kMov, st, 2, b.imm(1));
            b.end();
            continue;
        }
        if (in.op == Op::kEndPrim) {
            if (strips) {
                b.op(Op::kIAdd, st, 1, b.x(st, 1), b.x(st, 2));
                b.op(Op::kMov, st, 2, b.imm(0));
            }
            continue;
        }
        sh::Inst t = in;
        uint32_t nld = 0;
        for (Src& s : t.src) {
            if (s.file == File::kOutput) {
                s.file = File::kTemp, s.index += out;
                continue;
            }
            if (s.file != File::kInput) continue;
            if (s.index == pid || s.index == iid) {
                s.file = File::kTemp, s.index = ids + (s.index == pid ? 0 : 1), s.buf = 0, s.rel = sh::kNoRel;
                continue;
            }
            const uint32_t r = ld + nld++;
            b.op(Op::kIAdd, r, 0, b.x(a, 0), b.imm((s.buf * l.nin + slot[s.index]) * 16));
            if (s.rel != sh::kNoRel) b.mad(r, 1, b.x(s.rel, s.rel_comp), l.nin * 16, b.x(r, 0)), b.op(Op::kMov, r, 0, b.x(r, 1));
            b.load(r, 0xf, b.x(r, 0), kBinding);
            s.file = File::kTemp, s.index = r, s.buf = 0, s.rel = sh::kNoRel, s.rel_comp = 0;
        }
        if (t.dst.file == File::kOutput) t.dst.file = File::kTemp, t.dst.index += out;
        if (!cs.code.push(t)) return "out of memory";
    }

    // vertex shader of the draw: vertex slot + 1 is the index
    vs = sh::Module{};
    vs.stage = sh::Stage::kVertex;
    const uint32_t vid = vs.input(sh::Sem::kVertexId, 0);
    vs.sbuf(0, false);
    Builder v{vs};
    const uint32_t r = vs.temp(), val = vs.temp();
    v.load(val, 0x1, v.imm(kVtxOff * 4), 0);
    v.op(Op::kIAdd, r, 0, sh::isrc(vid, swz_rep(0)), v.imm(~0u));
    v.mad(r, 0, v.x(r, 0), l.nout * 16, v.x(val, 0));
    for (uint32_t o = 0; o < l.nout; ++o) {
        const sh::Io& io = gs.outputs[o];
        const uint32_t oi = vs.output(io.sem, io.index, io.mask);
        v.op(Op::kIAdd, r, 2, v.x(r, 0), v.imm(o * 16));
        v.load(val, 0xf, v.x(r, 2), 0);
        vs.emit(Op::kMov, sh::odst(oi, io.mask), rsrc(val));
    }
    if (cs.failed() || vs.failed()) return "out of memory";
    const char* err = nullptr;
    if (!sh::validate(cs, &err) || !sh::validate(vs, &err)) return err ? err : "lowered shader invalid";
    return nullptr;
}

} // namespace fb::apple_agx::gs
