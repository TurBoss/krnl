// Intel shader compiler: thread payloads, interpolation, sampler / data port / URB / render target messages
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Payload layouts, message descriptors and payload orders follow Mesa 21.3.9 for verx10 120 and 75: brw_fs.cpp
// (setup_vs_payload, setup_fs_payload_gfx6, assign_*_urb_setup, lower_fb_write_logical_send,
// lower_sampler_logical_send_gfx7, lower_varying_pull_constant_logical_send), brw_fs_visitor.cpp
// (emit_urb_writes, emit_interpolation_setup_gfx6), brw_vec4_visitor.cpp (emit_vertex), brw_fs_nir.cpp (interpolation,
// discard) and brw_eu.h.

#include "drivers/intel-xe/eu/isel.h"

namespace fb::xe::eu::cg {

namespace S = gpu::shader;

namespace {

constexpr uint32_t kMaxPayload = 15; // GRFs of any message

enum Bary : uint32_t { kPerspPixel, kPerspCentroid, kPerspSample, kNonPerspPixel, kNonPerspCentroid };

struct TexShape {
    uint8_t coords, grads;
    bool shadow, array;
};

TexShape shape(S::TexTarget t) {
    switch (t) {
    case S::TexTarget::k1D: case S::TexTarget::kBuffer: return {1, 1, false, false};
    case S::TexTarget::k2D: case S::TexTarget::kRect: return {2, 2, false, false};
    case S::TexTarget::k3D: case S::TexTarget::kCube: return {3, 3, false, false};
    case S::TexTarget::k1DArray: return {2, 1, false, true};
    case S::TexTarget::k2DArray: return {3, 2, false, true};
    case S::TexTarget::kCubeArray: return {4, 3, false, true};
    case S::TexTarget::kShadow1D: return {1, 1, true, false};
    case S::TexTarget::kShadow2D: case S::TexTarget::kShadowRect: return {2, 2, true, false};
    case S::TexTarget::kShadowCube: return {3, 3, true, false};
    case S::TexTarget::kShadow2DArray: return {3, 2, true, true};
    case S::TexTarget::kShadow1DArray: return {2, 1, true, true};
    case S::TexTarget::kShadowCubeArray: return {4, 3, true, true};
    case S::TexTarget::k2DMS: return {2, 2, false, false};
    case S::TexTarget::k2DMSArray: return {3, 2, false, true};
    }
    return {2, 2, false, false};
}

} // namespace

// ------------------------------------------------------------------------------------------- messages

Opnd Isel::payload(uint32_t grfs, bool last) {
    if (grfs > kMaxPayload) fail("message payload too long");
    return vreg(new_v(grfs, last ? RegKind::kLastPayload : RegKind::kPayload), Type::kUD);
}

void Isel::msg_mov(Opnd msg, uint32_t k, Opnd v) {
    msg.r = offset(retype(msg.r, v.r.type), k * kGrfBytes);
    emit(Op::kMov, msg, v);
}

void Isel::msg_header(Opnd msg, Opnd v) { width(emit(Op::kMov, typed(msg, v.r.type), v), 8).i.nomask = true; }

Opnd Isel::send(const Msg& d, Opnd msg, uint32_t mlen, uint32_t rlen, bool header) {
    VInst v;
    v.i.op = Op::kSend, v.i.exec = static_cast<uint8_t>(simd);
    if (!set_msg(v.i, d, mlen, 0, rlen, header, g)) fail(d.err ? d.err : "message length");
    Opnd r;
    if (rlen) r = vreg(new_v(rlen, RegKind::kResponse), Type::kUD);
    else r.r = null_reg();
    v.i.dst = r.r, v.vd = r.v;
    v.i.src[0] = msg.r, v.vs[0] = msg.v, v.i.src[1] = null_reg();
    push(v);
    return r;
}

Opnd Isel::resp(Opnd r, uint32_t comp, Type t) const {
    r.r = offset(retype(r.r, t), comp * wr * kGrfBytes);
    return r;
}

// ------------------------------------------------------------------------------------------- constants

const char* Isel::plan_constants() {
    bool driver = false;
    for (const S::Io& io : m.inputs)
        driver |= (m.stage == S::Stage::kVertex && io.sem == S::Sem::kVertexId) ||
                  (m.stage == S::Stage::kFragment && io.sem == S::Sem::kFragCoord) || io.sem == S::Sem::kNumGroups;
    Vec<PushRef> cand;
    if (driver) cand.push({kDriverCb, 0});
    for (const S::Image& i : m.images) cand.push({kDriverCb, 1u + i.unit});
    const size_t fixed = cand.size(); // never pulled
    auto note_pull = [&](uint16_t b) {
        for (uint16_t x : p.pull)
            if (x == b) return;
        p.pull.push(b);
    };
    for (const S::Inst& in : m.code) {
        const uint32_t ns = S::op_info(in.op).srcs;
        for (uint32_t k = 0; k < ns; ++k) {
            const S::Src& s = in.src[k];
            if (s.file != S::File::kConst) continue;
            if (s.rel != S::kNoRel) {
                note_pull(s.buf);
                continue;
            }
            bool seen = false;
            for (const PushRef& r : cand) seen |= r.binding == s.buf && r.vec4 == s.index;
            if (!seen) cand.push({s.buf, s.index});
        }
    }
    const size_t max = size_t{o.max_push_regs} * 2 > fixed ? size_t{o.max_push_regs} * 2 : fixed;
    for (size_t k = 0; k < cand.size(); ++k) {
        if (k < max) p.push.push(cand[k]);
        else note_pull(cand[k].binding);
    }
    if (p.push.size() & 1) p.push.push(p.push.back());
    p.push_regs = static_cast<uint32_t>(p.push.size() / 2);
    if (cand.failed() || p.push.failed() || p.pull.failed()) return "out of memory";
    if (p.pull.size() > kMaxPullBufs) return "too many pulled constant buffers";
    return nullptr;
}

// Constant buffer vec4 through an untyped surface read (Gfx12 varying pull constant path); lanes get
// their own offsets, so uniform and relative accesses share it. Indices outside the declaration read 0.
Opnd Isel::pulled_comp(const S::Src& s, uint32_t comp) {
    for (const Pulled& e : pulled)
        if (e.buf == s.buf && e.index == s.index && e.rel == s.rel && e.rel_comp == s.rel_comp) return e.c[comp];
    Pulled e{s.buf, s.index, s.rel, s.rel_comp, {}};
    uint32_t k = 0;
    while (k < p.pull.size() && p.pull[k] != s.buf) ++k;
    uint32_t decl = 0;
    for (const S::ConstBuf& c : m.cbufs)
        if (c.binding == s.buf) decl = c.vec4s;
    if (k == p.pull.size()) {
        fail("constant buffer not planned for pulling");
        return imm(0, Type::kUD);
    }
    Opnd idx;
    if (s.rel == S::kNoRel) {
        idx = imm(s.index, Type::kUD);
    } else {
        idx = vtmp(Type::kUD);
        emit(Op::kAdd, typed(idx, Type::kD), vreg(temp_v(s.rel, s.rel_comp & 3), Type::kD),
             imm(s.index, Type::kD));
    }
    const Opnd off = vtmp(Type::kUD);
    if (idx.r.is_imm()) {
        emit(Op::kMov, off, imm(idx.r.imm * 16, Type::kUD));
    } else {
        emit(Op::kShl, off, idx, imm(4, Type::kUD));
    }
    const Opnd msg = payload(wr);
    msg_mov(msg, 0, off);
    const Opnd r = send(hdc_untyped(false, static_cast<uint8_t>(kBtCbuf + k), 4, simd, g), msg, wr, 4 * wr);
    for (uint32_t c = 0; c < 4; ++c) {
        e.c[c] = vtmp(Type::kUD);
        emit(Op::kMov, e.c[c], resp(r, c, Type::kUD));
    }
    if (!idx.r.is_imm()) {
        cmp(kCmGe, idx, imm(decl, Type::kUD));
        for (uint32_t c = 0; c < 4; ++c) pmov(e.c[c], imm(0, Type::kUD));
    } else if (s.index >= decl) {
        for (uint32_t c = 0; c < 4; ++c) emit(Op::kMov, e.c[c], imm(0, Type::kUD));
    }
    if (!pulled.push(e)) fail("out of memory");
    return e.c[comp];
}

// ------------------------------------------------------------------------------------------- inputs

Opnd Isel::input(uint32_t idx, uint32_t comp) { return in[idx * 4 + comp]; }

bool Isel::used_inputs(Vec<uint8_t>& used) const {
    const size_t ni = m.inputs.size();
    if (!used.resize(ni)) return false;
    for (uint8_t& u : used) u = 0;
    for (const S::Inst& x : m.code)
        for (uint32_t k = 0; k < S::op_info(x.op).srcs; ++k)
            if (x.src[k].file == S::File::kInput && x.src[k].index < ni)
                for (uint32_t c = 0; c < 4; ++c) used[x.src[k].index] |= 1u << S::swz_comp(x.src[k].swizzle, c);
    return true;
}

const char* Isel::prologue() {
    const uint32_t ni = static_cast<uint32_t>(m.inputs.size());
    if (!in.resize(size_t{ni} * 4)) return "out of memory";
    for (Opnd& x : in) x = imm(0, Type::kUD);

    if (m.stage == S::Stage::kVertex && g.vec4_dispatch) return vs_vec4_prologue();
    if (m.stage == S::Stage::kVertex) {
        // g0 header, g1 URB handles, push constants, then 4 GRFs per vertex element (SoA)
        p.grf_start = 2, push_base = 2;
        uint32_t slots = 0, sgvs = 0;
        bool vid = false, iid = false;
        for (const S::Io& io : m.inputs) {
            if (io.sem == S::Sem::kGeneric) {
                p.vs_attrs.push({io.sem, io.index});
                ++slots;
            } else if (io.sem == S::Sem::kVertexId) {
                vid = true;
            } else if (io.sem == S::Sem::kInstanceId) {
                iid = true;
            } else {
                return "unsupported vertex input";
            }
        }
        sgvs = slots;
        if (vid || iid) ++slots;
        if (slots > 30) return "vertex inputs exceed the URB read length";
        p.vertex_id = vid, p.instance_id = iid;
        p.urb_read_regs = (slots + 1) / 2;
        const uint32_t base = push_base + p.push_regs;
        uint32_t at = 0;
        for (uint32_t i = 0; i < ni; ++i) {
            const S::Io& io = m.inputs[i];
            if (io.sem == S::Sem::kGeneric) {
                for (uint32_t c = 0; c < 4; ++c) in[i * 4 + c] = phys(base + 4 * at + c, Type::kUD);
                ++at;
            } else if (io.sem == S::Sem::kVertexId) {
                // hardware VertexID is relative to the first vertex / base vertex (Mesa vertex_id_zero_based)
                const Opnd v = vtmp(Type::kD);
                emit(Op::kAdd, v, phys(base + 4 * sgvs + 2, Type::kD), push_const(0, 0, Type::kD));
                for (uint32_t c = 0; c < 4; ++c) in[i * 4 + c] = typed(v, Type::kUD);
            } else {
                for (uint32_t c = 0; c < 4; ++c) in[i * 4 + c] = phys(base + 4 * sgvs + 3, Type::kUD);
            }
        }
        payload_end = base + 4 * slots;
        return p.vs_attrs.failed() ? "out of memory" : nullptr;
    }

    if (m.stage == S::Stage::kGeometry) return gs_prologue();
    if (m.stage == S::Stage::kCompute) return cs_prologue();

    // FS: g0, g1, barycentrics (x, y GRFs per 8 pixels, in mode order), source depth / W, push constants, setup data
    bool fragcoord = false;
    Vec<uint32_t> mode;
    if (!mode.resize(ni) || !attr_at.resize(ni)) return "out of memory";
    for (uint32_t i = 0; i < ni; ++i) {
        attr_at[i] = kNoV;
        const S::Io& io = m.inputs[i];
        mode[i] = ~0u;
        if (io.sem == S::Sem::kFragCoord) {
            fragcoord = true;
            continue;
        }
        if (io.sem == S::Sem::kFrontFace || io.sem == S::Sem::kLayer) continue;
        const bool flat = io.interp == S::Interp::kFlat || io.sem == S::Sem::kPrimitiveId || (o.flatshade && io.sem == S::Sem::kColor);
        attr_at[i] = static_cast<uint32_t>(p.fs_inputs.size());
        p.fs_inputs.push({io.sem, io.index, flat});
        if (!flat)
            mode[i] = io.interp == S::Interp::kNoPerspective ? (io.centroid ? kNonPerspCentroid : kNonPerspPixel)
                                                             : (io.centroid ? kPerspCentroid : kPerspPixel);
        if (!flat) p.bary_mask |= 1u << mode[i];
    }
    if (p.fs_inputs.failed()) return "out of memory";
    if (p.fs_inputs.size() > kSwizAttrs)
        if (const char* err = place_attrs()) return err;
    uint32_t next = 2;
    for (uint32_t b = 0; b < 6; ++b)
        if (p.bary_mask >> b & 1) bary_reg[b] = next, next += 2 * wr;
    if (fragcoord) {
        p.src_depth = p.src_w = true;
        src_depth_reg = next, src_w_reg = next + wr, next += 2 * wr;
    }
    p.grf_start = next, push_base = next;
    setup_base = push_base + p.push_regs;
    payload_end = setup_base + 2 * static_cast<uint32_t>(p.fs_inputs.size());

    bool loops = false;
    for (const S::Inst& x : m.code) p.kills |= x.op == S::Op::kKill, loops |= x.op == S::Op::kLoop;
    halts = p.kills && loops; // discarded pixels leave loops; elsewhere they go on for the derivatives of the others
    if (p.kills) {
        // f1.0 tracks the live pixels, starting from the dispatch mask in g1.7 (low word)
        Opnd f;
        f.r = flag(2);
        once(emit(Op::kMov, f, Opnd{scalar(grf(1, Type::kUW, 28)), kNoV}));
    }

    Vec<uint8_t> used;
    if (!used_inputs(used)) return "out of memory";

    const Reg facing = g.verx10 >= 120 ? grf(1, Type::kUD, 4) : grf(0, Type::kUD);
    for (uint32_t i = 0; i < ni; ++i) {
        const S::Io& io = m.inputs[i];
        if (io.sem == S::Sem::kFragCoord) {
            if (!used[i]) continue;
            // pixel corners from the subspan origins from g1.2 on (emit_interpolation_setup_gfx6)
            const bool apart = g.verx10 < 80 && simd == 16; // sources of a two register result have to span two registers
            const Opnd xy = apart ? vreg(new_v(1), Type::kUW) : vtmp(Type::kUW), yy = apart ? vreg(new_v(1), Type::kUW) : xy;
            for (uint32_t k = 0; apart && k < 2; ++k) {
                const Opnd at{region(grf(1, Type::kUW, 8 + 2 * k), 2, 4, 0), kNoV};
                emit(Op::kAdd, k ? yy : xy, at, Opnd{imm_v(k ? 0x11001100 : 0x10101010), kNoV}).i.nomask = true;
            }
            for (uint32_t h = 0; !apart && h < wr; ++h) {
                Opnd d = xy;
                d.r = offset(xy.r, h * kGrfBytes);
                const Opnd at{region(grf(1, Type::kUW, 8 + 8 * h), 1, 4, 0), kNoV};
                width(emit(Op::kAdd, d, at, Opnd{imm_v(0x11001010), kNoV}), 16).i.nomask = true;
            }
            Opnd px = xy, py = xy;
            if (apart) py = yy;
            else px.r = region(xy.r, 8, 4, 1), py.r = region(offset(xy.r, 8), 8, 4, 1);
            const Opnd x = vtmp(Type::kF), y = vtmp(Type::kF), yc = vtmp(Type::kF), z = vtmp(Type::kF),
                       w = vtmp(Type::kF);
            emit(Op::kMov, x, px);
            emit(Op::kAdd, x, x, Opnd{imm_f(0.5f), kNoV});
            emit(Op::kMov, y, py);
            emit(Op::kAdd, y, y, Opnd{imm_f(0.5f), kNoV});
            emit(Op::kMad, yc, push_const(0, 1, Type::kF), y, push_const(0, 0, Type::kF)); // y * scale + offset
            emit(Op::kMov, z, phys(src_depth_reg, Type::kF));
            math(kMathInv, w, phys(src_w_reg, Type::kF));
            in[i * 4 + 0] = typed(x, Type::kUD), in[i * 4 + 1] = typed(yc, Type::kUD);
            in[i * 4 + 2] = typed(z, Type::kUD), in[i * 4 + 3] = typed(w, Type::kUD);
            continue;
        }
        if (io.sem == S::Sem::kFrontFace) {
            if (!used[i]) continue;
            // bit 15 of the facing dword set = back facing; ASR spreads it, NOT gives ~0 for front facing
            const Opnd t = vtmp(Type::kD), f = vtmp(Type::kUD);
            emit(Op::kAsr, t, Opnd{scalar(retype(facing, Type::kW)), kNoV}, imm(15, Type::kD));
            emit(Op::kNot, f, typed(t, Type::kUD));
            for (uint32_t c = 0; c < 4; ++c) in[i * 4 + c] = f;
            continue;
        }
        if (io.sem == S::Sem::kLayer) { // render target array index in bits 26:16
            if (!used[i]) continue;
            const Opnd l = vtmp(Type::kUD);
            emit(Op::kShr, l, Opnd{scalar(facing), kNoV}, imm(16, Type::kUD));
            emit(Op::kAnd, l, l, imm(0x7ff, Type::kUD));
            for (uint32_t c = 0; c < 4; ++c) in[i * 4 + c] = l;
            continue;
        }
        const FsInput& fi = p.fs_inputs[attr_at[i]];
        const uint32_t setup = setup_base + 2 * attr_at[i];
        for (uint32_t c = 0; c < 4; ++c) {
            if (!(used[i] >> c & 1)) continue;
            // component c: dwords 4 * (c % 2) .. +3 of GRF setup + c / 2 hold (dx, dy, -, a0)
            const uint32_t at = setup + c / 2, b = (c % 2) * 16;
            const Opnd a0 = Opnd{scalar(grf(at, Type::kF, b + 12)), kNoV};
            const Opnd r = vtmp(Type::kF);
            if (fi.flat) {
                emit(Op::kMov, typed(r, Type::kUD), typed(a0, Type::kUD));
            } else if (g.has(Op::kPln)) {
                emit(Op::kPln, r, Opnd{scalar(grf(at, Type::kF, b)), kNoV}, phys(bary_reg[mode[i]], Type::kF));
            } else {
                const uint32_t br = bary_reg[mode[i]];
                const Opnd cx = Opnd{scalar(grf(at, Type::kF, b)), kNoV}, cy = Opnd{scalar(grf(at, Type::kF, b + 4)), kNoV};
                const Opnd t = vtmp(Type::kF);
                for (uint32_t h = 0; h < wr; ++h) {
                    width(emit(Op::kMad, part(t, h), a0, phys(br + 2 * h + 1, Type::kF), cy), 8, 8 * h);
                    width(emit(Op::kMad, part(r, h), part(t, h), phys(br + 2 * h, Type::kF), cx), 8, 8 * h);
                }
            }
            in[i * 4 + c] = typed(r, Type::kUD);
        }
    }
    return nullptr;
}

// SIMD4x2: channels 0-3 belong to the first vertex and 4-7 to the second one, and every value is the same in all four. g0
// header with the URB handles, push constants, a GRF per vertex element with its vec4 of both vertices.
const char* Isel::vs_vec4_prologue() {
    p.grf_start = 1, push_base = 1;
    const uint32_t ni = static_cast<uint32_t>(m.inputs.size()), base = push_base + p.push_regs;
    auto attr = [&](uint32_t slot, uint32_t c, Type t) { return Opnd{region(grf(base + slot, t, c * 4), 4, 4, 0), kNoV}; };
    uint32_t slots = 0;
    for (uint32_t i = 0; i < ni; ++i) {
        const S::Io& io = m.inputs[i];
        if (io.sem != S::Sem::kGeneric) continue;
        p.vs_attrs.push({io.sem, io.index});
        for (uint32_t c = 0; c < 4; ++c) emit(Op::kMov, in[i * 4 + c] = vtmp(Type::kUD), attr(slots, c, Type::kUD));
        ++slots;
    }
    const uint32_t ids = slots;
    for (uint32_t i = 0; i < ni; ++i) {
        const S::Io& io = m.inputs[i];
        if (io.sem == S::Sem::kGeneric) continue;
        if (io.sem != S::Sem::kVertexId && io.sem != S::Sem::kInstanceId) return "unsupported vertex input";
        const bool vid = io.sem == S::Sem::kVertexId;
        (vid ? p.vertex_id : p.instance_id) = true, slots = ids + 1;
        const Opnd v = vtmp(Type::kD);
        if (vid) emit(Op::kAdd, v, attr(ids, 2, Type::kD), push_const(0, 0, Type::kD)); // relative to the first vertex
        else emit(Op::kMov, v, attr(ids, 3, Type::kD));
        for (uint32_t c = 0; c < 4; ++c) in[i * 4 + c] = typed(v, Type::kUD);
    }
    if (slots > 30) return "vertex inputs exceed the URB read length";
    if (!slots) slots = 1; // a read length of 0 locks up the hardware
    p.urb_read_regs = (slots + 1) / 2;
    payload_end = base + slots < kFirstGrf ? kFirstGrf : base + slots;
    return p.vs_attrs.failed() ? "out of memory" : nullptr;
}

// ------------------------------------------------------------------------------------------- texturing

void Isel::kill(const S::Inst& x) {
    if (m.stage != S::Stage::kFragment) return fail("KILL outside a fragment shader");
    Opnd n;
    n.r = null_reg(Type::kUD);
    VInst* c;
    if (x.src[0].file == S::File::kNone) {
        c = &emit(Op::kCmp, n, phys(0, Type::kUD), phys(0, Type::kUD));
        c->i.cmod = kCmNz;
    } else {
        Opnd v = fetch(x.src[0], 0, Type::kUD, false);
        if (v.r.is_imm()) v = materialize(v);
        c = &emit(Op::kCmp, n, v, imm(0, Type::kUD));
        c->i.cmod = kCmZ;
    }
    // predicated on and updating f1.0: discarded pixels stay off
    c->i.pred = kPredNormal, c->i.flag = 2;
    if (!halts) return;
    VInst& h = emit(Op::kHalt, Opnd{null_reg(Type::kD), kNoV});
    h.i.pred = kPredNormal, h.i.pred_inv = true, h.i.flag = 2;
}

// One sampler message for all channels, or one per 8 channels where SIMD16 has none (gradients) or it is too long.
// dw2: header dword 2 (sampler_header); gather4 always has a header (brw shader_opcode_needs_header)
void Isel::sample(const SamplerMsg& s, const Vec<Opnd>& arg, Opnd res[4], uint32_t mask, bool sat, uint32_t dw2) {
    SamplerMsg d = s;
    const bool fetch_op = s.op == Sample::kLd || s.op == Sample::kLd2dmsW || s.op == Sample::kLd2dms;
    if (fetch_op || s.op == Sample::kResinfo) d.sampler = 0; // without sampler state
    // the descriptor has 4 bits for the sampler: a header moves the state pointer of g0.3 for higher ones
    const bool g4 = s.op == Sample::kGather4 || s.op == Sample::kGather4C;
    const uint32_t n = static_cast<uint32_t>(arg.size()), bank = d.sampler / 16u, hdr = bank || g4 || dw2 ? 1 : 0;
    d.sampler &= 15;
    const bool split = simd == 16 && (s.op == Sample::kDerivs || s.op == Sample::kDerivCompare || hdr + n * wr > kMaxMlen);
    const uint32_t parts = split ? 2 : 1, pw = wr / parts;
    if (arg.failed() || hdr + n * pw > kMaxMlen) return fail("sampler message too long");
    Opnd head;
    if (hdr) {
        head = vreg(new_v(1), Type::kUD);
        width(emit(Op::kMov, head, imm(0, Type::kUD)), 8).i.nomask = true;
        Opnd ptr = head;
        ptr.r = grf(0, Type::kUD, 12);
        const Opnd g0{scalar(ptr.r), kNoV};
        once(emit(Op::kAnd, ptr, g0, imm(0xffffffe0u, Type::kUD))).partial = true;
        Opnd from = ptr;
        from.r = scalar(ptr.r);
        if (bank) once(emit(Op::kAdd, ptr, from, imm(bank * 16 * kSamplerStateBytes, Type::kUD))).partial = true;
        if (dw2) {
            Opnd d2 = head;
            d2.r = grf(0, Type::kUD, 8);
            once(emit(Op::kMov, d2, imm(dw2, Type::kUD))).partial = true;
        }
    }
    for (uint32_t c = 0; c < 4; ++c)
        if (mask >> c & 1) res[c] = vtmp(Type::kUD);
    for (uint32_t h = 0; h < parts; ++h) {
        auto narrow = [&](VInst& v) -> VInst& { return split ? width(v, 8, 8 * h) : v; };
        const Opnd msg = payload(hdr + n * pw);
        if (hdr) msg_header(msg, head);
        for (uint32_t k = 0; k < n; ++k) msg_mov(msg, hdr + k * pw, split ? part(arg[k], h) : arg[k]), narrow(code.back());
        d.simd = static_cast<uint8_t>(8 * pw);
        const Opnd r = send(eu::sampler(d, g), msg, hdr + n * pw, 4 * pw, hdr);
        narrow(code.back());
        for (uint32_t c = 0; c < 4; ++c) {
            if (!(mask >> c & 1)) continue;
            Opnd from = r, to = split ? part(res[c], h) : res[c];
            from.r = offset(r.r, c * pw * kGrfBytes);
            if (sat) from = typed(from, Type::kF), to = typed(to, Type::kF);
            narrow(emit(Op::kMov, to, from)).i.sat = sat;
        }
        if (err) return;
    }
}

// Level of detail of explicit cube gradients: with m the major axis and s, t the others, a face coordinate s / m has the
// derivative (ds - s / m * dm) / m, and a face is size texels wide over [-1, 1].
Opnd Isel::cube_lod(const Opnd p[3], const Opnd g[2][3], Opnd size) {
    auto f = [&](Op op, Opnd a, Opnd b = {}, Opnd c = {}) {
        const Opnd r = vtmp(Type::kF);
        emit(op, r, a, b, c);
        return r;
    };
    auto max = [&](Opnd a, Opnd b) {
        const Opnd r = f(Op::kSel, a, b);
        code.back().i.cmod = kCmGe;
        return r;
    };
    Opnd v[3][3], a[3]; // coordinates and both gradients in registers
    for (uint32_t k = 0; k < 3; ++k)
        for (uint32_t c = 0; c < 3; ++c) v[k][c] = f(Op::kMov, k ? g[k - 1][c] : p[c]);
    for (uint32_t c = 0; c < 3; ++c) a[c] = v[0][c], a[c].r.abs = true;
    auto choose = [&](Opnd t, Opnd e) {
        const Opnd r = f(Op::kSel, t, e);
        code.back().i.pred = kPredNormal;
        return r;
    };
    // (s, t, m) is (x, y, z) for the z axis, (x, z, y) for y and (y, z, x) for x
    const Opnd nz = max(a[0], a[1]), ny = max(a[0], a[2]);
    Opnd q[3][3];
    cmp(kCmGe, a[1], ny);
    for (uint32_t k = 0; k < 3; ++k) q[k][0] = choose(v[k][0], v[k][1]), q[k][2] = choose(v[k][1], v[k][0]);
    cmp(kCmGe, a[2], nz);
    for (uint32_t k = 0; k < 3; ++k) {
        q[k][0] = choose(v[k][0], q[k][0]), q[k][1] = choose(v[k][1], v[k][2]), q[k][2] = choose(v[k][2], q[k][2]);
    }
    const Opnd rm = vtmp(Type::kF);
    math(kMathInv, rm, q[0][2]);
    Opnd s[2] = {f(Op::kMul, q[0][0], rm), f(Op::kMul, q[0][1], rm)}, len[2];
    for (uint32_t k = 0; k < 2; ++k) {
        Opnd d[2];
        for (uint32_t c = 0; c < 2; ++c) {
            Opnd n = s[c];
            n.r.neg = true;
            d[c] = f(Op::kMul, f(Op::kMad, q[k + 1][c], n, q[k + 1][2]), rm);
        }
        len[k] = f(Op::kMad, f(Op::kMul, d[0], d[0]), d[1], d[1]);
    }
    const Opnd w = f(Op::kMov, typed(size, Type::kD)), l = vtmp(Type::kF);
    math(kMathLog, l, f(Op::kMul, f(Op::kMul, w, w), max(len[0], len[1])));
    return f(Op::kAdd, f(Op::kMul, l, imm(0x3f000000u, Type::kF)), imm(0xbf800000u, Type::kF));
}

// Scales a direction so that its largest component is 1 or -1 (nir_normalize_cubemap_coords.c), which the sampler's
// level of detail needs where a quad reaches beyond the edge of its face.
void Isel::cube_coord(Opnd c[3]) {
    Opnd major;
    for (uint32_t k = 0; k < 3; ++k) {
        if (c[k].r.is_imm()) c[k] = materialize(c[k]);
        Opnd a = c[k];
        a.r.abs = true, a.r.neg = false;
        const Opnd t = vtmp(Type::kF);
        if (k) emit(Op::kSel, t, major, a).i.cmod = kCmGe;
        else emit(Op::kMov, t, a);
        major = t;
    }
    const Opnd r = vtmp(Type::kF);
    math(kMathInv, r, major);
    for (uint32_t k = 0; k < 3; ++k) {
        const Opnd t = vtmp(Type::kF);
        emit(Op::kMul, t, c[k], r);
        c[k] = t;
    }
}

void Isel::tex(const S::Inst& x) {
    const bool fs = m.stage == S::Stage::kFragment;
    if (x.unit >= kMaxTexUnits) return fail("texture unit beyond 31");
    const TexShape sh = shape(x.target);
    const S::Op op = x.op;
    p.tex_mask |= 1u << x.unit;
    SamplerMsg sm;
    sm.bti = static_cast<uint8_t>(kBtTex + x.unit), sm.sampler = x.unit;
    const bool txf = op == S::Op::kTxf, txs = op == S::Op::kTxs;
    const bool cube = x.target == S::TexTarget::kCube || x.target == S::TexTarget::kCubeArray ||
                      x.target == S::TexTarget::kShadowCube || x.target == S::TexTarget::kShadowCubeArray;
    const bool rect = (x.target == S::TexTarget::kRect || x.target == S::TexTarget::kShadowRect) && !txf && !txs;

    Opnd coord[4], ref;
    const Type ct = txf ? Type::kD : Type::kF;
    for (uint32_t c = 0; c < sh.coords && !txs; ++c) coord[c] = fetch(x.src[0], c, ct, !txf);
    if (sh.shadow && op != S::Op::kLodq && !txs)
        ref = x.target == S::TexTarget::kShadowCubeArray ? fetch(x.src[1], 1, Type::kF, true) : fetch(x.src[0], sh.coords, Type::kF, true);
    if (op == S::Op::kTxp) {
        const Opnd r = vtmp(Type::kF);
        Opnd w = fetch(x.src[0], 3, Type::kF, true);
        if (w.r.is_imm()) w = materialize(w);
        math(kMathInv, r, w);
        for (uint32_t c = 0; c < sh.coords; ++c) {
            const Opnd t = vtmp(Type::kF);
            emit(Op::kMul, t, coord[c], r);
            coord[c] = t;
        }
        if (sh.shadow) {
            const Opnd t = vtmp(Type::kF);
            emit(Op::kMul, t, ref, r);
            ref = t;
        }
    }
    if (rect) p.rect_mask |= 1u << x.unit;
    uint32_t dw2 = 0;
    if (S::has_tex_offset(x)) {
        if (txf || rect) { // not applied by the sampler (brw_nir.c lower_txf_offset, lower_rect_offset)
            for (uint32_t c = 0; c < sh.coords && c < 3; ++c) {
                if (!x.offset[c]) continue;
                if (coord[c].r.is_imm()) coord[c] = materialize(coord[c]);
                const Opnd t = vtmp(ct);
                const uint32_t v = txf ? static_cast<uint32_t>(int32_t{x.offset[c]}) : __builtin_bit_cast(uint32_t, static_cast<float>(x.offset[c]));
                emit(Op::kAdd, t, coord[c], imm(v, ct));
                coord[c] = t;
            }
        } else {
            dw2 = sampler_header(x.offset[0], x.offset[1], x.offset[2], 0, 0);
        }
    }
    Opnd size[4]; // of level 0
    if (cube && op == S::Op::kTxd) {
        Vec<Opnd> lod;
        lod.push(imm(0, Type::kUD));
        sm.op = Sample::kResinfo;
        sample(sm, lod, size, 1, false);
    }
    if (cube && !txs && op != S::Op::kTxd) cube_coord(coord); // gradients belong to the given coordinate

    // all operands first: fetching one may need a message of its own
    Vec<Opnd> arg;
    auto put = [&](Opnd v) { arg.push(v); };
    if (op == S::Op::kTg4) { // reference first for gather4_c, like sample_c
        sm.op = sh.shadow ? Sample::kGather4C : Sample::kGather4;
        const int8_t none[3] = {0, 0, 0}, *off = rect ? none : x.offset; // rectangles have it in their coordinates
        if (!sh.shadow) dw2 = sampler_header(off[0], off[1], 0, m.imm[x.src[1].index * 4 + S::swz_comp(x.src[1].swizzle, 0)] & 3, 0);
        if (sh.shadow) put(ref);
        for (uint32_t c = 0; c < sh.coords; ++c) put(coord[c]);
    } else if (op == S::Op::kLodq) {
        sm.op = Sample::kQueryLod; // (clamped LOD, unclamped LOD), as Mesa uses it for nir_texop_lod
        for (uint32_t c = 0; c < sh.coords; ++c) put(coord[c]);
    } else if (txs) {
        // cube surfaces have Depth = cubes - 1 (render_state.cc, as isl), so resinfo .z is the cube count (brw: no divide)
        sm.op = Sample::kResinfo;
        put(fetch(x.src[0], 0, Type::kUD, false));
    } else if (txf) { // the level or sample; no MCS surface: the fetch takes zero for its value
        const bool ms = S::is_ms(x.target);
        sm.op = !ms ? Sample::kLd : g.verx10 >= 90 ? Sample::kLd2dmsW : Sample::kLd2dms;
        const Opnd at = fetch(x.src[1], 0, ms ? Type::kUD : Type::kD, false);
        Vec<Param> order;
        if (!sampler_params(sm.op, sh.coords, false, false, order, g)) return fail("texel fetch parameters");
        for (const Param k : order) {
            if (k <= Param::kAi) put(coord[static_cast<uint32_t>(k)]);
            else if (k == Param::kSi || k == Param::kLod) put(at);
            else put(imm(0, ms ? Type::kUD : Type::kD));
        }
    } else if (op == S::Op::kTxd && cube) { // the sampler has no cube gradients (brw_nir.c lower_txd_cb)
        sm.op = sh.shadow ? Sample::kLodCompare : Sample::kLod;
        Opnd grad[2][3];
        for (uint32_t k = 0; k < 2; ++k)
            for (uint32_t c = 0; c < 3; ++c) grad[k][c] = fetch(x.src[1 + k], c, Type::kF, true);
        if (sh.shadow) put(ref);
        put(cube_lod(coord, grad, size[0]));
        cube_coord(coord);
        for (uint32_t c = 0; c < sh.coords; ++c) put(coord[c]);
    } else if (op == S::Op::kTxd) {
        sm.op = sh.shadow ? Sample::kDerivCompare : Sample::kDerivs;
        if (sh.shadow) put(ref);
        for (uint32_t c = 0; c < sh.coords; ++c) {
            put(coord[c]);
            for (uint32_t k = 1; k <= 2 && c < sh.grads; ++k)
                put(fetch(x.src[k], c, Type::kF, true));
        }
    } else {
        Opnd lod;
        bool has_lod = true;
        if (op == S::Op::kTxl || (!fs && op == S::Op::kTxb)) {
            sm.op = sh.shadow ? Sample::kLodCompare : Sample::kLod;
            lod = fetch(x.src[1], 0, Type::kF, true);
        } else if (op == S::Op::kTxb) {
            sm.op = sh.shadow ? Sample::kBiasCompare : Sample::kBias;
            lod = fetch(x.src[1], 0, Type::kF, true);
        } else if (!fs) {
            sm.op = sh.shadow ? Sample::kLodCompare : Sample::kLod; // no derivatives outside the FS: level 0
            lod = imm(0, Type::kF);
        } else {
            sm.op = sh.shadow ? Sample::kCompare : Sample::kSample;
            has_lod = false;
        }
        if (sh.shadow) put(ref);
        if (has_lod) put(lod);
        for (uint32_t c = 0; c < sh.coords; ++c) put(coord[c]);
    }
    Opnd res[4];
    sample(sm, arg, res, x.dst.mask & S::kMaskAll, x.dst.sat && !txs, dw2);
    if (err) return;
    for (uint32_t c = 0; c < 4; ++c)
        if (x.dst.mask >> c & 1) store(x.dst, c, res[c]);
}

// ------------------------------------------------------------------------------------------- outputs

// VUE: header, position, clip distances in slots 2 / 3 when written, varyings
// Attributes without a swizzle follow the slots of the stage before; inputs from elsewhere fill the holes
const char* Isel::place_attrs() {
    if (!o.prev_vue) return "more than 16 varyings without a vertex layout";
    const Vec<VueSlot>& vue = *o.prev_vue;
    Vec<FsInput> list;
    Vec<uint32_t> slot;
    uint32_t first = ~0u, n = 0;
    for (const FsInput& in : p.fs_inputs) {
        uint32_t s = 0;
        for (uint32_t k = 0; k < vue.size() && !s; ++k)
            if (vue[k].sem == in.sem && vue[k].index == in.index) s = k + 2;
        if (!slot.push(s)) return "out of memory";
        if (s && s < first) first = s;
    }
    p.fs_first_slot = first == ~0u ? 2 : first & ~1u;
    for (uint32_t k = 0; k < kMaxAttrs; ++k)
        if (!list.push({S::Sem::kGeneric, 0, false, true})) return "out of memory";
    for (uint32_t pass = 0; pass < 2; ++pass)
        for (uint32_t k = 0; k < slot.size(); ++k) {
            if (!slot[k] != (pass == 1)) continue;
            uint32_t at = slot[k] - p.fs_first_slot;
            if (pass)
                for (at = 0; at < kMaxAttrs && !list[at].hole;) ++at;
            if (at >= kMaxAttrs) return "more varyings than attributes";
            list[at] = p.fs_inputs[k], n = n > at + 1 ? n : at + 1;
            for (uint32_t& a : attr_at)
                if (a == k) a = S::kMaxIo + at; // marked as final
        }
    for (uint32_t& a : attr_at)
        if (a != kNoV) a -= S::kMaxIo;
    p.fs_inputs.clear();
    for (uint32_t k = 0; k < n; ++k)
        if (!p.fs_inputs.push(list[k])) return "out of memory";
    return nullptr;
}

void Isel::plan_vue() {
    const uint32_t no = static_cast<uint32_t>(m.outputs.size());
    Vec<uint32_t>& slot = vue_out;
    uint32_t pos = kNoV, clip[2] = {kNoV, kNoV};
    for (uint32_t i = 0; i < no; ++i) {
        const S::Io& io = m.outputs[i];
        if (io.sem == S::Sem::kPosition) pos = i;
        else if (io.sem == S::Sem::kPointSize) point_out = i;
        else if (io.sem == S::Sem::kLayer) layer_out = i;
        else if (io.sem == S::Sem::kClipDist && io.index < 2) clip[io.index] = i;
    }
    slot.push(kNoV), slot.push(pos);
    if (clip[0] != kNoV || clip[1] != kNoV) {
        slot.push(clip[0]), slot.push(clip[1]);
        p.clip_slots = static_cast<uint8_t>((clip[0] != kNoV ? 1 : 0) | (clip[1] != kNoV ? 2 : 0));
        p.vue.push({S::Sem::kClipDist, 0}), p.vue.push({S::Sem::kClipDist, 1});
    }
    auto find = [&](S::Sem sem, uint8_t index) {
        for (uint32_t i = 0; i < no; ++i)
            if (m.outputs[i].sem == sem && m.outputs[i].index == index) return i;
        return kNoV;
    };
    // Colours first: the facing selects between them only in the first attributes of a fragment shader
    Vec<uint32_t> order;
    for (uint32_t pass = 0; pass < 2; ++pass)
        for (uint32_t i = 0; i < no; ++i)
            if ((m.outputs[i].sem == S::Sem::kColor || m.outputs[i].sem == S::Sem::kBackColor) == !pass) order.push(i);
    if (order.failed()) return fail("out of memory");
    for (uint32_t i : order) {
        const S::Io& io = m.outputs[i];
        if (io.sem == S::Sem::kClipDist && io.index >= 2) return fail("clip distance index beyond 7");
        if (io.sem == S::Sem::kPosition || io.sem == S::Sem::kPointSize || io.sem == S::Sem::kClipDist || io.sem == S::Sem::kLayer)
            continue;
        if (io.sem == S::Sem::kBackColor && find(S::Sem::kColor, io.index) != kNoV) continue;
        slot.push(i);
        p.vue.push({io.sem, io.index});
        // INPUTATTR_FACING reads the back colour from the slot after the front colour
        const uint32_t back = io.sem == S::Sem::kColor ? find(S::Sem::kBackColor, io.index) : kNoV;
        if (back != kNoV) slot.push(back), p.vue.push({S::Sem::kBackColor, io.index});
    }
    p.point_size = point_out != kNoV, p.layer = layer_out != kNoV;
    p.vue_slots = static_cast<uint32_t>(slot.size());
    if (slot.failed() || p.vue.failed()) fail("out of memory");
}

Opnd Isel::vue_comp(uint32_t slot, uint32_t comp) {
    const uint32_t from = slot ? vue_out[slot] : comp == 3 ? point_out : comp == 1 ? layer_out : kNoV;
    return from == kNoV ? imm(0, Type::kUD) : vreg(out_v(from, slot ? comp : 0), Type::kUD);
}

// Writes the outputs as a VUE at OWORD at of the URB entry, plus off per channel.
void Isel::vue_write(Opnd handle, uint32_t at, const Opnd* off, bool eot) {
    const uint32_t hdr = off ? 2 : 1;
    for (uint32_t s = 0; s < vue_out.size(); s += 2) {
        const uint32_t ns = vue_out.size() - s >= 2 ? 2 : 1;
        const bool last = eot && s + ns >= vue_out.size();
        const Opnd msg = payload(hdr + 4 * ns, last);
        msg_header(msg, handle);
        if (off) msg_mov(msg, 1, *off);
        for (uint32_t j = 0; j < ns; ++j)
            for (uint32_t c = 0; c < 4; ++c) msg_mov(msg, hdr + 4 * j + c, vue_comp(s + j, c));
        send(urb(Urb::kWrite, at + s, off, false, g), msg, hdr + 4 * ns, 0, true);
        code.back().i.eot = last;
    }
}

// Message of rows GRFs after a header with the URB handles; off: offset per vertex
Opnd Isel::urb_header_vec4(uint32_t rows, const Opnd* off, const Opnd* channels, bool last) {
    const Opnd msg = payload(1 + rows, last);
    msg_header(msg, phys(0, Type::kUD));
    auto dword = [&](uint32_t n) { return Opnd{grf(0, Type::kUD, n * 4), msg.v}; };
    if (off) { // dwords 3 and 4
        VInst& v = width(emit(Op::kMov, dword(3), Opnd{region(off->r, 4, 1, 0), off->v}), 2);
        v.i.nomask = v.partial = true;
    }
    if (m.stage == S::Stage::kGeometry) once(emit(Op::kMov, dword(2), imm(0, Type::kUD))).partial = true; // primitive type in g0
    const Opnd g05{scalar(grf(0, Type::kUD, 20)), kNoV};
    if (!channels) {
        once(emit(Op::kOr, dword(5), g05, imm(kUrbAllChannels, Type::kUD))).partial = true;
        return msg;
    }
    auto lane = [&](Opnd v, uint32_t l) { return v.r = scalar(offset(v.r, l * 4)), v; };
    const Opnd all = vtmp(Type::kUD), keep = vtmp(Type::kUD);
    once(emit(Op::kShl, all, lane(*channels, 4), imm(4, Type::kUD)));
    once(emit(Op::kOr, all, lane(all, 0), lane(*channels, 0)));
    once(emit(Op::kAnd, keep, g05, imm(~kUrbAllChannels, Type::kUD)));
    once(emit(Op::kOr, dword(5), lane(keep, 0), lane(all, 0))).partial = true;
    return msg;
}

// A vec4 of both vertices
void Isel::urb_row_vec4(Opnd msg, uint32_t row, Opnd v[4]) {
    uint32_t in_regs = 0;
    for (uint32_t c = 0; c < 4; ++c) in_regs += !v[c].r.is_imm();
    const bool same = v[0].r.is_imm() && v[1].r.imm == v[0].r.imm && v[2].r.imm == v[0].r.imm && v[3].r.imm == v[0].r.imm && !in_regs;
    if (in_regs < 4) msg_header(Opnd{offset(msg.r, row * kGrfBytes), msg.v}, same ? v[0] : imm(0, Type::kUD));
    for (uint32_t c = 0; c < 4; ++c) {
        if (v[c].r.is_imm() && (same || !v[c].r.imm)) continue;
        Opnd d{grf(row, Type::kUD, c * 4), msg.v};
        d.r.hstride = 4;
        if (!v[c].r.is_imm()) v[c].r = region(v[c].r, 4, 1, 0);
        VInst& w = width(emit(Op::kMov, d, v[c]), 2);
        w.i.nomask = true, w.partial = in_regs < 4 || c;
    }
}

void Isel::vue_write_vec4(uint32_t at, const Opnd* off, bool eot) {
    const uint32_t n = static_cast<uint32_t>(vue_out.size()), max = (kMaxPayload - 1) & ~1u;
    for (uint32_t s = 0; s < n; s += max) {
        const uint32_t ns = n - s < max ? n - s : max, rows = (ns + 1) & ~1u;
        const bool last = eot && s + ns >= n;
        const Opnd msg = urb_header_vec4(rows, off, nullptr, last);
        for (uint32_t j = 0; j < rows; ++j) {
            Opnd v[4];
            for (uint32_t c = 0; c < 4; ++c) v[c] = j < ns ? vue_comp(s + j, c) : imm(0, Type::kUD);
            urb_row_vec4(msg, 1 + j, v);
        }
        UrbVec4Msg u;
        u.offset = at + s / 2, u.per_slot = off, u.complete = last && m.stage == S::Stage::kVertex;
        send(urb_vec4(u, g), msg, 1 + rows, 0, true);
        code.back().i.eot = last;
    }
}

void Isel::rt_writes() {
    if (halts) emit(Op::kHalt, Opnd{null_reg(Type::kD), kNoV}); // halted channels resume here
    const uint32_t no = static_cast<uint32_t>(m.outputs.size());
    constexpr uint32_t kNone = ~0u;
    uint32_t color[8] = {kNone, kNone, kNone, kNone, kNone, kNone, kNone, kNone}, depth_out = kNone, src1 = kNone;
    for (uint32_t i = 0; i < no; ++i) {
        const S::Io& io = m.outputs[i];
        if (io.sem == S::Sem::kColor && io.index < 8) color[io.index] = i;
        else if (io.sem == S::Sem::kDepth) depth_out = i;
        else if (io.sem == S::Sem::kColor1) src1 = i;
        else return fail("unsupported fragment output");
    }
    if (m.color0_all && color[0] != kNone)
        for (uint32_t r = 1; r < o.rt_count && r < 8; ++r) color[r] = color[0];
    p.writes_depth = depth_out != kNone;
    uint32_t last = kNone;
    for (uint32_t r = 0; r < 8; ++r)
        if (color[r] != kNone) p.color_mask |= static_cast<uint8_t>(1u << r), last = r;
    p.dual_source = src1 != kNone && !last; // the second colour is dropped beside further targets
    const uint32_t hdr = g.verx10 < 110 && p.color_mask > 1 ? 2 : 0; // g0 and g1
    for (uint32_t r = 0; r < 8; ++r) {
        const bool null_rt = last == kNone;
        if (!null_rt && color[r] == kNone) continue;
        const bool is_last = null_rt || r == last;
        const bool a0 = o.src0_alpha && !null_rt && r && color[0] != kNone && color[r] != color[0];
        const uint32_t at = hdr + (a0 ? wr : 0), zat = at + (p.dual_source ? 8 : 4) * wr; // alpha, colours, depth
        const uint32_t mlen = zat + (depth_out != kNone ? wr : 0);
        const Opnd msg = payload(mlen, is_last);
        if (hdr) {
            auto field = [&](uint32_t dw, Type t) { return Opnd{offset(grf(0, t), dw * 4), msg.v}; };
            for (uint32_t k = 0; k < 2; ++k) msg_header(Opnd{offset(msg.r, k * kGrfBytes), msg.v}, phys(k, Type::kUD));
            const Opnd g00{scalar(grf(0, Type::kUD)), kNoV};
            if (a0) once(emit(Op::kOr, field(0, Type::kUD), g00, imm(kRtSrc0Alpha, Type::kUD))).partial = true;
            once(emit(Op::kMov, field(2, Type::kUD), imm(r, Type::kUD))).partial = true;
            if (p.kills) once(emit(Op::kMov, field(15, Type::kUW), Opnd{flag(2), kNoV})).partial = true;
        }
        if (a0) msg_mov(msg, hdr, vreg(out_v(color[0], 3), Type::kUD));
        for (uint32_t c = 0; c < 4; ++c)
            msg_mov(msg, at + c * wr, null_rt ? imm(0, Type::kUD) : vreg(out_v(color[r], c), Type::kUD));
        for (uint32_t c = 0; p.dual_source && c < 4; ++c) msg_mov(msg, at + (4 + c) * wr, vreg(out_v(src1, c), Type::kUD));
        if (depth_out != kNone) msg_mov(msg, zat, vreg(out_v(depth_out, 0), Type::kUD));
        RtMsg rt;
        rt.bti = rt.index = static_cast<uint8_t>(r), rt.simd = static_cast<uint8_t>(simd);
        rt.last = is_last, rt.null_rt = null_rt && g.verx10 >= 110, rt.src0_alpha = a0, rt.header = hdr;
        rt.dual_source = p.dual_source;
        send(rt_write(rt, g), msg, mlen, 0, hdr);
        code.back().i.op = Op::kSendc, code.back().i.eot = is_last;
        if (p.kills) code.back().i.pred = kPredNormal, code.back().i.flag = 2;
        if (null_rt) break;
    }
}

const char* Isel::epilogue() {
    if (m.stage == S::Stage::kVertex) {
        plan_vue();
        if (err) return err;
        if (g.vec4_dispatch) vue_write_vec4(0, nullptr, true);
        else vue_write(phys(1, Type::kUD), 0, nullptr, true);
    } else if (m.stage == S::Stage::kGeometry) {
        gs_end();
    } else if (m.stage == S::Stage::kCompute) {
        cs_end();
    } else {
        rt_writes();
    }
    return err;
}

} // namespace fb::xe::eu::cg
