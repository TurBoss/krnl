// Intel Gen12 shader compiler: thread payloads, interpolation, sampler / data port / URB / render target messages
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Payload layouts, message descriptors and payload orders follow Mesa 21.3.9 for verx10 120: brw_fs.cpp
// (setup_vs_payload, setup_fs_payload_gfx6, assign_*_urb_setup, lower_fb_write_logical_send,
// lower_sampler_logical_send_gfx7, lower_varying_pull_constant_logical_send), brw_fs_visitor.cpp
// (emit_urb_writes, emit_interpolation_setup_gfx6), brw_fs_nir.cpp (interpolation, discard) and brw_eu.h.

#include "drivers/intel-xe/eu/isel.h"

namespace fb::xe::eu::cg {

namespace S = gpu::shader;

namespace {

// Message types and descriptor fields (brw_eu_defines.h, brw_eu.h)
constexpr uint32_t kSampleMsg = 0, kSampleB = 1, kSampleL = 2, kSampleC = 3, kSampleD = 4, kSampleBC = 5,
                   kSampleLC = 6, kLd = 7, kResinfo = 10;
constexpr uint32_t kSamplerSimd8 = 1;
constexpr uint32_t kUrbSimd8Write = 7;
constexpr uint32_t kRtWrite = 12, kRtSimd8SingleSource = 4;
constexpr uint32_t kUntypedRead4 = 0x00006000; // msg_type 1 (untyped surface read), SIMD8, all 4 channels

enum Bary : uint32_t { kPerspPixel, kPerspCentroid, kPerspSample, kNonPerspPixel, kNonPerspCentroid };

uint32_t sampler_desc(uint32_t bti, uint32_t sampler, uint32_t msg) {
    return bti | (sampler & 0xf) << 8 | msg << 12 | kSamplerSimd8 << 17;
}

struct TexShape {
    uint8_t coords, grads;
    bool shadow, array;
};

TexShape shape(S::TexTarget t) {
    switch (t) {
    case S::TexTarget::k1D: return {1, 1, false, false};
    case S::TexTarget::k2D: case S::TexTarget::kRect: return {2, 2, false, false};
    case S::TexTarget::k3D: case S::TexTarget::kCube: return {3, 3, false, false};
    case S::TexTarget::k1DArray: return {2, 1, false, true};
    case S::TexTarget::k2DArray: return {3, 2, false, true};
    case S::TexTarget::kCubeArray: return {4, 3, false, true};
    case S::TexTarget::kShadow1D: return {1, 1, true, false};
    case S::TexTarget::kShadow2D: case S::TexTarget::kShadowRect: return {2, 2, true, false};
    case S::TexTarget::kShadowCube: return {3, 3, true, false};
    case S::TexTarget::kShadow2DArray: return {3, 2, true, true};
    }
    return {2, 2, false, false};
}

} // namespace

// ------------------------------------------------------------------------------------------- messages

void Isel::msg_mov(uint32_t k, Opnd v) {
    if (k >= kMsgRegs) return fail("message payload too long");
    emit(Op::kMov, phys(kMsgBase + k, v.r.type), v);
}

Opnd Isel::resp(uint32_t k, Type t) { return phys(kRespBase + k, t); }

void Isel::send(uint8_t sfid, uint32_t desc, uint32_t ex_desc, bool eot, bool sendc) {
    VInst v;
    v.i.op = sendc ? Op::kSendc : Op::kSend;
    v.i.sfid = sfid, v.i.desc = desc, v.i.ex_desc = ex_desc, v.i.eot = eot;
    v.i.dst = (desc >> 20 & 0x1f) ? grf(kRespBase, Type::kUD) : null_reg();
    v.i.src[0] = grf(kMsgBase, Type::kUD), v.i.src[1] = null_reg();
    push(v);
}

// ------------------------------------------------------------------------------------------- constants

const char* Isel::plan_constants() {
    bool driver = false;
    for (const S::Io& io : m.inputs)
        driver |= (m.stage == S::Stage::kVertex && io.sem == S::Sem::kVertexId) ||
                  (m.stage == S::Stage::kFragment && io.sem == S::Sem::kFragCoord);
    Vec<PushRef> cand;
    if (driver) cand.push({kDriverCb, 0});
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
    const size_t max = size_t{o.max_push_regs} * 2;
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
    msg_mov(0, off);
    send(kSfidDataCache1, msg_desc(1, 4, false) | kUntypedRead4 | (kBtCbuf + k), 0, false);
    for (uint32_t c = 0; c < 4; ++c) {
        e.c[c] = vtmp(Type::kUD);
        emit(Op::kMov, e.c[c], resp(c, Type::kUD));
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

const char* Isel::prologue() {
    const uint32_t ni = static_cast<uint32_t>(m.inputs.size());
    if (!in.resize(size_t{ni} * 4)) return "out of memory";
    for (Opnd& x : in) x = imm(0, Type::kUD);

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
        uint32_t g = 0;
        for (uint32_t i = 0; i < ni; ++i) {
            const S::Io& io = m.inputs[i];
            if (io.sem == S::Sem::kGeneric) {
                for (uint32_t c = 0; c < 4; ++c) in[i * 4 + c] = phys(base + 4 * g + c, Type::kUD);
                ++g;
            } else if (io.sem == S::Sem::kVertexId) {
                // hardware VertexID is relative to the first vertex / base vertex (Mesa vertex_id_zero_based)
                const Opnd v = vtmp(Type::kD);
                emit(Op::kAdd, v, phys(base + 4 * sgvs + 2, Type::kD), push_const(0, 0, Type::kD));
                for (uint32_t c = 0; c < 4; ++c) in[i * 4 + c] = typed(v, Type::kUD);
            } else {
                for (uint32_t c = 0; c < 4; ++c) in[i * 4 + c] = phys(base + 4 * sgvs + 3, Type::kUD);
            }
        }
        ra_lo = base + 4 * slots;
        return p.vs_attrs.failed() ? "out of memory" : nullptr;
    }

    // FS: g0, g1, barycentrics (2 GRFs each in mode order), source depth / W, push constants, setup data
    bool fragcoord = false;
    Vec<uint32_t> mode;
    if (!mode.resize(ni)) return "out of memory";
    for (uint32_t i = 0; i < ni; ++i) {
        const S::Io& io = m.inputs[i];
        mode[i] = ~0u;
        if (io.sem == S::Sem::kFragCoord) {
            fragcoord = true;
            continue;
        }
        if (io.sem == S::Sem::kFrontFace) continue;
        const bool flat = io.interp == S::Interp::kFlat || (o.flatshade && io.sem == S::Sem::kColor);
        p.fs_inputs.push({io.sem, io.index, flat});
        if (!flat)
            mode[i] = io.interp == S::Interp::kNoPerspective ? (io.centroid ? kNonPerspCentroid : kNonPerspPixel)
                                                             : (io.centroid ? kPerspCentroid : kPerspPixel);
        if (!flat) p.bary_mask |= 1u << mode[i];
    }
    if (p.fs_inputs.failed()) return "out of memory";
    if (p.fs_inputs.size() > 16) return "more than 16 varyings";
    uint32_t next = 2;
    for (uint32_t b = 0; b < 6; ++b)
        if (p.bary_mask >> b & 1) bary_reg[b] = next, next += 2;
    if (fragcoord) {
        p.src_depth = p.src_w = true;
        src_depth_reg = next++, src_w_reg = next++;
    }
    p.grf_start = next, push_base = next;
    setup_base = push_base + p.push_regs;
    ra_lo = setup_base + 2 * static_cast<uint32_t>(p.fs_inputs.size());

    for (const S::Inst& x : m.code) p.kills |= x.op == S::Op::kKill;
    if (p.kills) {
        // f1.0 tracks the live pixels, starting from the dispatch mask in g1.7 (low word)
        Opnd f;
        f.r = flag(2);
        VInst& v = emit(Op::kMov, f, Opnd{scalar(grf(1, Type::kUW, 28)), kNoV});
        v.i.exec = 1, v.i.nomask = true;
    }

    // components read anywhere
    Vec<uint8_t> used;
    if (!used.resize(ni)) return "out of memory";
    for (uint8_t& u : used) u = 0;
    for (const S::Inst& x : m.code) {
        const uint32_t ns = S::op_info(x.op).srcs;
        for (uint32_t k = 0; k < ns; ++k)
            if (x.src[k].file == S::File::kInput && x.src[k].index < ni)
                for (uint32_t c = 0; c < 4; ++c) used[x.src[k].index] |= 1u << S::swz_comp(x.src[k].swizzle, c);
    }

    uint32_t n = 0;
    for (uint32_t i = 0; i < ni; ++i) {
        const S::Io& io = m.inputs[i];
        if (io.sem == S::Sem::kFragCoord) {
            if (!used[i]) continue;
            // pixel corners from the subspan origins in g1.2 / g1.3 (emit_interpolation_setup_gfx6)
            const Opnd xy = vtmp(Type::kUW);
            VInst& a = emit(Op::kAdd, xy, Opnd{region(grf(1, Type::kUW, 8), 1, 4, 0), kNoV}, Opnd{imm_v(0x11001010), kNoV});
            a.i.exec = 16, a.i.nomask = true;
            Opnd px = xy, py = xy;
            px.r = region(xy.r, 8, 4, 1), py.r = region(offset(xy.r, 8), 8, 4, 1);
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
            // g1.1 bit 15 set = back facing; ASR spreads it, NOT gives ~0 for front facing
            const Opnd t = vtmp(Type::kD), f = vtmp(Type::kUD);
            emit(Op::kAsr, t, Opnd{scalar(grf(1, Type::kW, 4)), kNoV}, imm(15, Type::kD));
            emit(Op::kNot, f, typed(t, Type::kUD));
            for (uint32_t c = 0; c < 4; ++c) in[i * 4 + c] = f;
            continue;
        }
        const FsInput& fi = p.fs_inputs[n];
        const uint32_t setup = setup_base + 2 * n++;
        for (uint32_t c = 0; c < 4; ++c) {
            if (!(used[i] >> c & 1)) continue;
            // component c: dwords 4 * (c % 2) .. +3 of GRF setup + c / 2 hold (dx, dy, -, a0)
            const uint32_t g = setup + c / 2, b = (c % 2) * 16;
            const Opnd a0 = Opnd{scalar(grf(g, Type::kF, b + 12)), kNoV};
            const Opnd r = vtmp(Type::kF);
            if (fi.flat) {
                emit(Op::kMov, r, a0);
            } else {
                const uint32_t br = bary_reg[mode[i]];
                const Opnd cx = Opnd{scalar(grf(g, Type::kF, b)), kNoV}, cy = Opnd{scalar(grf(g, Type::kF, b + 4)), kNoV};
                const Opnd t = vtmp(Type::kF);
                emit(Op::kMad, t, a0, phys(br + 1, Type::kF), cy);
                emit(Op::kMad, r, t, phys(br, Type::kF), cx);
            }
            in[i * 4 + c] = typed(r, Type::kUD);
        }
    }
    return nullptr;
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
}

// Scales a cube direction so that its largest component is 1 (Mesa nir_normalize_cubemap_coords): the sampler
// derives a wrong level of detail from quads whose uncovered pixels lie beyond the edge of a face otherwise.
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
    if (x.unit >= kMaxTexUnits) return fail("texture unit beyond 15");
    const TexShape sh = shape(x.target);
    const S::Op op = x.op;
    p.tex_mask |= 1u << x.unit;
    const uint32_t bti = kBtTex + x.unit;
    const bool txf = op == S::Op::kTxf, txs = op == S::Op::kTxs;
    if (txs && x.target == S::TexTarget::kCubeArray) return fail("TXS on cube arrays");
    if (op == S::Op::kTxd && sh.shadow) return fail("TXD with depth compare");

    Opnd coord[4], ref;
    const Type ct = txf ? Type::kD : Type::kF;
    for (uint32_t c = 0; c < sh.coords && !txs; ++c) coord[c] = fetch(x.src[0], c, ct, !txf);
    if (sh.shadow) ref = fetch(x.src[0], sh.coords, Type::kF, true);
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
    if ((x.target == S::TexTarget::kRect || x.target == S::TexTarget::kShadowRect) && !txf && !txs) {
        // unnormalized coordinates: divide by the level 0 size
        msg_mov(0, imm(0, Type::kUD));
        send(kSfidSampler, msg_desc(1, 4, false) | sampler_desc(bti, x.unit, kResinfo), 0, false);
        for (uint32_t c = 0; c < 2; ++c) {
            const Opnd sz = vtmp(Type::kF), r = vtmp(Type::kF), t = vtmp(Type::kF);
            emit(Op::kMov, sz, resp(c, Type::kD));
            math(kMathInv, r, sz);
            emit(Op::kMul, t, coord[c], r);
            coord[c] = t;
        }
    }

    const bool cube = x.target == S::TexTarget::kCube || x.target == S::TexTarget::kCubeArray ||
                      x.target == S::TexTarget::kShadowCube;
    if (cube && !txs && op != S::Op::kTxd) cube_coord(coord); // gradients belong to the given coordinate

    uint32_t n = 0, msg = 0;
    auto put = [&](Opnd v) { msg_mov(n++, v); };
    if (txs) {
        msg = kResinfo;
        put(fetch(x.src[0], 0, Type::kUD, false));
    } else if (txf) {
        msg = kLd;
        put(coord[0]);
        put(sh.coords >= 2 ? coord[1] : imm(0, Type::kD));
        put(fetch(x.src[1], 0, Type::kD, false));
        for (uint32_t c = 2; c < sh.coords; ++c) put(coord[c]);
    } else if (op == S::Op::kTxd) {
        msg = kSampleD;
        for (uint32_t c = 0; c < sh.coords; ++c) {
            put(coord[c]);
            if (c < sh.grads) put(fetch(x.src[1], c, Type::kF, true)), put(fetch(x.src[2], c, Type::kF, true));
        }
    } else {
        Opnd lod;
        bool has_lod = true;
        if (op == S::Op::kTxl || (!fs && op == S::Op::kTxb)) {
            msg = sh.shadow ? kSampleLC : kSampleL;
            lod = fetch(x.src[1], 0, Type::kF, true);
        } else if (op == S::Op::kTxb) {
            msg = sh.shadow ? kSampleBC : kSampleB;
            lod = fetch(x.src[1], 0, Type::kF, true);
        } else if (!fs) {
            msg = sh.shadow ? kSampleLC : kSampleL; // no derivatives outside the FS: level 0
            lod = imm(0, Type::kF);
        } else {
            msg = sh.shadow ? kSampleC : kSampleMsg;
            has_lod = false;
        }
        if (sh.shadow) put(ref);
        if (has_lod) put(lod);
        for (uint32_t c = 0; c < sh.coords; ++c) put(coord[c]);
    }
    if (err) return;
    send(kSfidSampler, msg_desc(n, 4, false) | sampler_desc(bti, x.unit, msg), 0, false);

    // results
    const bool float_ret = !txs;
    Opnd res[4];
    for (uint32_t c = 0; c < 4; ++c) {
        if (!(x.dst.mask >> c & 1)) continue;
        res[c] = vtmp(Type::kUD);
        VInst& v = emit(Op::kMov, x.dst.sat && float_ret ? typed(res[c], Type::kF) : res[c],
                        resp(c, x.dst.sat && float_ret ? Type::kF : Type::kUD));
        v.i.sat = x.dst.sat && float_ret;
    }
    for (uint32_t c = 0; c < 4; ++c) {
        if (!(x.dst.mask >> c & 1)) continue;
        if (in_memory(x.dst)) array_write(x.dst, c, res[c]);
        else emit(Op::kMov, dst_comp(x.dst, c), res[c]);
    }
}

// ------------------------------------------------------------------------------------------- outputs

void Isel::urb_writes() {
    // VUE: header, position, clip distances in slots 2 / 3 when written, padded to an even slot, varyings
    const uint32_t no = static_cast<uint32_t>(m.outputs.size());
    constexpr uint32_t kNone = ~0u;
    Vec<uint32_t> slot; // output index per VUE slot
    uint32_t pos = kNone, psize = kNone, clip[2] = {kNone, kNone};
    for (uint32_t i = 0; i < no; ++i) {
        const S::Io& io = m.outputs[i];
        if (io.sem == S::Sem::kPosition) pos = i;
        else if (io.sem == S::Sem::kPointSize) psize = i;
        else if (io.sem == S::Sem::kClipDist && io.index < 2) clip[io.index] = i;
    }
    slot.push(kNone), slot.push(pos);
    if (clip[0] != kNone || clip[1] != kNone) {
        slot.push(clip[0]), slot.push(clip[1]);
        p.clip_slots = static_cast<uint8_t>((clip[0] != kNone ? 1 : 0) | (clip[1] != kNone ? 2 : 0));
        p.vue.push({S::Sem::kClipDist, 0}), p.vue.push({S::Sem::kClipDist, 1});
    }
    auto find = [&](S::Sem sem, uint8_t index) {
        for (uint32_t i = 0; i < no; ++i)
            if (m.outputs[i].sem == sem && m.outputs[i].index == index) return i;
        return kNone;
    };
    for (uint32_t i = 0; i < no; ++i) {
        const S::Io& io = m.outputs[i];
        if (io.sem == S::Sem::kPosition || io.sem == S::Sem::kPointSize || io.sem == S::Sem::kClipDist) {
            if (io.sem == S::Sem::kClipDist && io.index >= 2) return fail("clip distance index beyond 7");
            continue;
        }
        if (io.sem == S::Sem::kBackColor && find(S::Sem::kColor, io.index) != kNone) continue;
        slot.push(i);
        p.vue.push({io.sem, io.index});
        // INPUTATTR_FACING reads the back colour from the slot after the front colour
        const uint32_t back = io.sem == S::Sem::kColor ? find(S::Sem::kBackColor, io.index) : kNone;
        if (back != kNone) slot.push(back), p.vue.push({S::Sem::kBackColor, io.index});
    }
    p.point_size = psize != kNone;
    p.vue_slots = static_cast<uint32_t>(slot.size());
    if (slot.failed() || p.vue.failed()) return fail("out of memory");

    auto comp = [&](uint32_t s, uint32_t c) -> Opnd {
        if (s == 0) return c == 3 && psize != kNone ? vreg(out_v(psize, 0), Type::kUD) : imm(0, Type::kUD);
        return slot[s] == kNone ? imm(0, Type::kUD) : vreg(out_v(slot[s], c), Type::kUD);
    };
    for (uint32_t s = 0; s < slot.size(); s += 2) {
        const uint32_t ns = slot.size() - s >= 2 ? 2 : 1;
        VInst& h = emit(Op::kMov, phys(kMsgBase, Type::kUD), phys(1, Type::kUD));
        h.i.nomask = true;
        for (uint32_t j = 0; j < ns; ++j)
            for (uint32_t c = 0; c < 4; ++c) msg_mov(1 + 4 * j + c, comp(s + j, c));
        const bool last = s + ns >= slot.size();
        send(kSfidUrb, msg_desc(1 + 4 * ns, 0, true) | (s & 0x7ff) << 4 | kUrbSimd8Write, 0, last);
    }
}

void Isel::rt_writes() {
    const uint32_t no = static_cast<uint32_t>(m.outputs.size());
    constexpr uint32_t kNone = ~0u;
    uint32_t color[8] = {kNone, kNone, kNone, kNone, kNone, kNone, kNone, kNone}, depth_out = kNone;
    for (uint32_t i = 0; i < no; ++i) {
        const S::Io& io = m.outputs[i];
        if (io.sem == S::Sem::kColor && io.index < 8) color[io.index] = i;
        else if (io.sem == S::Sem::kDepth) depth_out = i;
        else return fail("unsupported fragment output");
    }
    if (m.color0_all && color[0] != kNone)
        for (uint32_t r = 1; r < o.rt_count && r < 8; ++r) color[r] = color[0];
    p.writes_depth = depth_out != kNone;
    uint32_t last = kNone;
    for (uint32_t r = 0; r < 8; ++r)
        if (color[r] != kNone) p.color_mask |= static_cast<uint8_t>(1u << r), last = r;
    for (uint32_t r = 0; r < 8; ++r) {
        const bool null_rt = last == kNone;
        if (!null_rt && color[r] == kNone) continue;
        for (uint32_t c = 0; c < 4; ++c)
            msg_mov(c, null_rt ? imm(0, Type::kUD) : vreg(out_v(color[r], c), Type::kUD));
        uint32_t mlen = 4;
        if (depth_out != kNone) msg_mov(mlen++, vreg(out_v(depth_out, 0), Type::kUD));
        const bool is_last = null_rt || r == last;
        const uint32_t desc = msg_desc(mlen, 0, false) | r | kRtSimd8SingleSource << 8 | (is_last ? 1u << 12 : 0) |
                              kRtWrite << 14;
        const uint32_t ex = r << 12 | (null_rt ? 1u << 20 : 0);
        send(kSfidRenderCache, desc, ex, is_last, true);
        if (p.kills) code.back().i.pred = kPredNormal, code.back().i.flag = 2;
        if (null_rt) break;
    }
}

const char* Isel::epilogue() {
    if (m.stage == S::Stage::kVertex) urb_writes();
    else rt_writes();
    return err;
}

} // namespace fb::xe::eu::cg
