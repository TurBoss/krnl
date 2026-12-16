// Intel Gen12 shader compiler: geometry shaders (SIMD8, one primitive per channel)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Payload, control data and URB entry layout as Mesa 27.0 has them for verx10 120: brw_compile_gs.cpp, brw_from_nir.cpp
// (emit_gs_vertex, emit_gs_control_data_bits) and brw_lower_logical_sends.cpp.
//
// One URB entry holds the output of a primitive: the vertex count in 32 bytes of its own unless it is known at compile
// time, then a bit per vertex that ends the strip after it, then the vertices, each a VUE of an even number of slots.
//
// With more than one invocation the channels are invocations of the same primitive, each with an URB entry of its own.

#include "drivers/intel-xe/eu/isel.h"

namespace fb::xe::eu::cg {

namespace S = gpu::shader;

namespace {

constexpr uint32_t kEntryOwords = 2048; // of 16 bytes, the largest URB entry
constexpr uint32_t kPreload = 12;       // input vec4s read at the start of the program, more are read where they are used

uint32_t align(uint32_t v, uint32_t a) { return (v + a - 1) / a * a; }

} // namespace

// g0 header, g1 URB handles and invocation ids, the primitive id, a GRF of URB handles per input vertex, push constants
const char* Isel::gs_prologue() {
    if (!o.prev_vue) return "geometry shader without a vertex layout";
    const uint32_t nv = S::gs_prim_vertices(m.gs_in);
    uint32_t next = 2;
    for (size_t i = 0; i < m.inputs.size(); ++i) {
        if (m.inputs[i].sem == S::Sem::kInvocationId) {
            const Opnd id = vreg(new_v(1), Type::kUD);
            emit(Op::kShr, id, phys(1, Type::kUD), imm(27, Type::kUD));
            for (uint32_t c = 0; c < 4; ++c) in[i * 4 + c] = id;
        }
        if (m.inputs[i].sem != S::Sem::kPrimitiveId) continue;
        if (!p.gs_prim_id) p.gs_prim_id = true, ++next;
        for (uint32_t c = 0; c < 4; ++c) in[i * 4 + c] = phys(2, Type::kUD);
    }
    gs.vertices = next, next += nv;
    p.grf_start = push_base = next;
    payload_end = next + p.push_regs;
    gs.handle = vreg(new_v(1), Type::kUD);
    width(emit(Op::kAnd, gs.handle, phys(1, Type::kUD), imm(0xffff, Type::kUD)), 8).i.nomask = true;

    Vec<GsVertexIn> need;
    for (const S::Inst& x : m.code) {
        const uint32_t ns = S::op_info(x.op).srcs;
        for (uint32_t k = 0; k < ns; ++k) {
            const S::Src& s = x.src[k];
            if (s.file != S::File::kInput || s.rel != S::kNoRel || S::gs_prim_input(m.inputs[s.index].sem)) continue;
            bool seen = false;
            for (const GsVertexIn& e : need) seen |= e.input == s.index && e.vertex == s.buf;
            if (!seen) need.push({s.index, s.buf, S::kNoRel, 0, {}});
        }
    }
    if (need.size() <= kPreload)
        for (GsVertexIn& e : need) {
            gs_read(gs_vertex(e.vertex), e);
            gs.in.push(e);
        }
    return need.failed() || gs.in.failed() ? "out of memory" : gs_plan();
}

// URB handle of an input vertex. Invocations of one primitive share a dword per vertex instead of a GRF.
Opnd Isel::gs_vertex(uint32_t v) {
    if (m.gs_invocations == 1) return phys(gs.vertices + v, Type::kUD);
    return {scalar(grf(gs.vertices + v / 8, Type::kUD, v % 8 * 4)), kNoV};
}

void Isel::gs_read(Opnd handle, GsVertexIn& e) {
    const S::Io& io = m.inputs[e.input];
    for (Opnd& c : e.c) c = imm(0, Type::kUD);
    uint32_t slot = 0;
    if (io.sem == S::Sem::kPosition) {
        slot = 1;
    } else if (io.sem != S::Sem::kPointSize) {
        const Vec<VueSlot>& vue = *o.prev_vue;
        while (slot < vue.size() && (vue[slot].sem != io.sem || vue[slot].index != io.index)) ++slot;
        if (slot == vue.size()) return; // not written by the vertex shader
        slot += 2;
    }
    const Opnd msg = payload(1);
    if (handle.v == kNoV) msg_header(msg, handle);
    else msg_mov(msg, 0, handle);
    const Opnd r = send(urb(Urb::kRead, slot, false, false), msg, 1, 4, true);
    for (uint32_t c = 0; c < (slot ? 4 : 1); ++c) {
        e.c[c] = vtmp(Type::kUD);
        emit(Op::kMov, e.c[c], resp(r, slot ? c : 3, Type::kUD)); // the point size is in dword 3 of the header
    }
}

Opnd Isel::gs_input(const S::Src& s, uint32_t comp) {
    if (S::gs_prim_input(m.inputs[s.index].sem)) return input(s.index, comp);
    auto same = [&](const GsVertexIn& e) {
        return e.input == s.index && e.vertex == s.buf && e.rel == s.rel && e.rel_comp == s.rel_comp;
    };
    for (const GsVertexIn& e : gs.in)
        if (same(e)) return e.c[comp];
    for (const GsVertexIn& e : gs.used)
        if (same(e)) return e.c[comp];
    GsVertexIn e{s.index, s.buf, s.rel, s.rel_comp, {}};
    Opnd h = gs_vertex(s.buf);
    if (s.rel != S::kNoRel) {
        const Opnd idx = vreg(temp_v(s.rel, s.rel_comp & 3), Type::kD), sel = vtmp(Type::kUD);
        emit(Op::kMov, sel, gs_vertex(0)); // an index out of range reads vertex 0
        for (uint32_t k = 1; k < S::gs_prim_vertices(m.gs_in); ++k) {
            cmp(kCmZ, idx, imm(k - s.buf, Type::kD));
            pmov(sel, gs_vertex(k));
        }
        h = sel;
    }
    gs_read(h, e);
    if (!gs.used.push(e)) fail("out of memory");
    return e.c[comp];
}

// The vertex count is known when every vertex is output outside of control flow.
const char* Isel::gs_plan() {
    plan_vue();
    if (err) return err;
    uint32_t depth = 0, loops = 0, emits = 0, ends = 0;
    bool in_loop = false;
    gs.fixed = true;
    Vec<bool> kind; // of the open blocks: loop
    for (const S::Inst& x : m.code) {
        if (x.op == S::Op::kRet && !depth) break;
        if (x.op == S::Op::kIf || x.op == S::Op::kLoop) {
            ++depth, loops += x.op == S::Op::kLoop;
            kind.push(x.op == S::Op::kLoop);
        } else if ((x.op == S::Op::kEndIf || x.op == S::Op::kEndLoop) && depth) {
            --depth, loops -= kind.back();
            kind.pop();
        } else if (x.op == S::Op::kEmit) {
            ++emits, gs.fixed &= !depth, in_loop |= loops != 0;
            gs.cuts |= ends != 0;
        } else if (x.op == S::Op::kEndPrim) {
            ++ends, gs.cuts |= loops != 0, gs.fixed &= !depth;
        } else if (x.op == S::Op::kRet) {
            gs.fixed = false;
        }
    }
    if (kind.failed()) return "out of memory";
    const uint32_t max = gs.max = m.gs_max_vertices;
    gs.cuts &= m.gs_out != S::GsPrim::kPoints && emits;
    gs.total = emits < max ? emits : max;
    gs.guard = in_loop || emits > max;
    gs.stride = align(p.vue_slots, 2);
    const uint32_t ctl = gs.cuts ? align(max, 256) / 128 : 0;
    gs.base = (gs.fixed ? 0 : 2) + ctl;
    const uint32_t owords = gs.base + max * gs.stride;
    if (owords > kEntryOwords) return "geometry shader output exceeds a URB entry";
    if (p.vue_slots > 62) return "geometry shader vertex too large";
    p.gs_entry_rows = owords ? align(owords, 4) / 4 : 1;
    p.gs_invocations = m.gs_invocations, p.gs_ctl_hwords = ctl / 2, p.gs_fixed = gs.fixed, p.gs_vertices = gs.guard && !gs.fixed ? max : gs.total;
    if (gs.fixed) {
        if (gs.cuts && !gs.words.resize(ctl * 4)) return "out of memory";
        for (uint32_t& w : gs.words) w = 0;
        return nullptr;
    }
    auto zero = [&](Opnd& r) {
        r = vtmp(Type::kUD);
        emit(Op::kMov, r, imm(0, Type::kUD));
    };
    zero(gs.count), zero(gs.off);
    if (gs.cuts) zero(gs.bits);
    return nullptr;
}

// Stores the strip ends of the up to 32 vertices before the current one.
void Isel::gs_write_cuts() {
    const uint32_t at = 2; // after the vertex count
    if (gs.max <= 32) {
        const Opnd msg = payload(2);
        msg_header(msg, gs.handle), msg_mov(msg, 1, gs.bits);
        send(urb(Urb::kWrite, at, false, false), msg, 2, 0, true);
        return;
    }
    const Opnd last = vtmp(Type::kUD), dw = vtmp(Type::kUD), c = vtmp(Type::kUD), mask = vtmp(Type::kUD);
    emit(Op::kAdd, typed(last, Type::kD), typed(gs.count, Type::kD), imm(~0u, Type::kD));
    emit(Op::kShr, dw, last, imm(5, Type::kUD));
    emit(Op::kAnd, c, dw, imm(3, Type::kUD));
    emit(Op::kShl, mask, imm(0x10000, Type::kUD), c); // the dword of the OWORD, in bits 19:16
    const bool slot = gs.max > 128;
    const uint32_t hdr = slot ? 3 : 2;
    const Opnd msg = payload(hdr + 4);
    msg_header(msg, gs.handle);
    if (slot) {
        const Opnd ow = vtmp(Type::kUD);
        emit(Op::kShr, ow, dw, imm(2, Type::kUD));
        msg_mov(msg, 1, ow);
    }
    msg_mov(msg, hdr - 1, mask);
    for (uint32_t k = 0; k < 4; ++k) msg_mov(msg, hdr + k, gs.bits);
    cmp(kCmNz, gs.count, imm(0, Type::kUD));
    send(urb(Urb::kWrite, at, slot, true), msg, hdr + 4, 0, true);
    code.back().i.pred = kPredNormal;
}

void Isel::gs_emit() {
    if (gs.fixed) {
        if (gs.n >= gs.total) return;
        const bool last = ++gs.n == gs.total;
        vue_write(gs.handle, gs.base + (gs.n - 1) * gs.stride, nullptr, last && !gs.cuts);
        if (!last) return;
        if (gs.cuts) gs_end();
        gs.ended = returned = true; // nothing after the last vertex has an effect
        return;
    }
    if (!gs.max) return;
    const Opnd none{null_reg(Type::kD), kNoV};
    if (gs.guard) {
        cmp(kCmL, gs.count, imm(gs.max, Type::kUD));
        emit(Op::kIf, none).i.pred = kPredNormal;
    }
    if (gs.cuts && gs.max > 32) {
        const Opnd low = vtmp(Type::kUD);
        emit(Op::kAnd, low, gs.count, imm(31, Type::kUD));
        cmp(kCmZ, low, imm(0, Type::kUD));
        emit(Op::kIf, none).i.pred = kPredNormal;
        gs_write_cuts();
        emit(Op::kMov, gs.bits, imm(0, Type::kUD));
        emit(Op::kEndif, none);
    }
    vue_write(gs.handle, gs.base, &gs.off, false);
    emit(Op::kAdd, gs.off, gs.off, imm(gs.stride, Type::kUD));
    emit(Op::kAdd, gs.count, gs.count, imm(1, Type::kUD));
    if (gs.guard) emit(Op::kEndif, none);
}

void Isel::gs_end_prim() {
    if (!gs.cuts) return;
    if (gs.fixed) {
        if (gs.n) gs.words[(gs.n - 1) / 32] |= 1u << (gs.n - 1) % 32;
        return;
    }
    // without a vertex so far this sets bit 31: cleared before vertex 0, and beyond the last strip when there is no flush
    const Opnd last = vtmp(Type::kUD), bit = vtmp(Type::kUD);
    emit(Op::kAdd, typed(last, Type::kD), typed(gs.count, Type::kD), imm(~0u, Type::kD));
    emit(Op::kShl, bit, imm(1, Type::kUD), last);
    emit(Op::kOr, gs.bits, gs.bits, bit);
}

// The writes that end the thread
void Isel::gs_end() {
    if (gs.ended) return;
    if (gs.fixed && gs.cuts) {
        for (uint32_t k = 0; k < gs.words.size(); k += 8) {
            const bool last = k + 8 >= gs.words.size();
            const Opnd msg = payload(9, last);
            msg_header(msg, gs.handle);
            for (uint32_t c = 0; c < 8; ++c) msg_mov(msg, 1 + c, imm(gs.words[k + c], Type::kUD));
            send(urb(Urb::kWrite, k / 4, false, false), msg, 9, 0, true);
            code.back().i.eot = last;
        }
        return;
    }
    if (gs.fixed) { // no vertices: a write without channels
        const Opnd msg = payload(3, true);
        msg_header(msg, gs.handle), msg_mov(msg, 1, imm(0, Type::kUD)), msg_mov(msg, 2, imm(0, Type::kUD));
        send(urb(Urb::kWrite, 0, false, true), msg, 3, 0, true);
    } else {
        if (gs.cuts) gs_write_cuts();
        const Opnd msg = payload(2, true);
        msg_header(msg, gs.handle), msg_mov(msg, 1, gs.count);
        send(urb(Urb::kWrite, 0, false, false), msg, 2, 0, true);
    }
    code.back().i.eot = true;
}

} // namespace fb::xe::eu::cg
