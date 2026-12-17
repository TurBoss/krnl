// Intel shader compiler: control and evaluation shaders of Gfx7.5 (hull and domain shaders, SIMD4x2)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Haswell PRM volume 7, 3D Pipeline - Hull Shader (HS) Stage, 3D Pipeline - Domain Shader (DS) Stage and URB messages.
//
// A hull thread runs two invocations of one patch, four channels each. The instances of a patch count on a semaphore in the
// URB as they end: the last one releases the input vertices. The patch header has places for the levels of the domain only.
// Levels without one, and those the hardware needs changed, also have a slot among the values of the patch, where the
// evaluation shader finds them.

#include "drivers/intel-xe/eu/isel.h"

namespace fb::xe::eu::cg {

namespace S = gpu::shader;

namespace {

constexpr uint32_t kMaxPatchOwords = 2048; // of the largest URB entry
constexpr uint32_t kMaxPatchRegs = 24;     // of the payload of an evaluation shader, values further on are read by messages
constexpr uint32_t kHandleRegs = S::kMaxPatchVertices / 8;
constexpr uint32_t kPreload = 12;          // of these read at the start of the program, more are read where they are used

Opnd one(Opnd v) { return v.r = scalar(v.r), v; }

} // namespace

// Register with the dwords of one entry or, as a vec4 for each invocation or vertex, of two
Opnd Isel::quads(Opnd r, uint32_t comp) { return r.r = region(offset(r.r, comp * 4), 4, 4, 0), r; }

// OWORD of the patch header with the levels of an output and the dword in it of each component, 4 for those without a place
uint32_t Isel::level_place(S::Sem sem, uint8_t at[4]) const {
    const bool outer = sem == S::Sem::kTessOuter, quad = tess.domain == S::Domain::kQuads;
    const bool iso = tess.domain == S::Domain::kIsolines;
    const uint32_t n = outer ? (quad ? 4 : iso ? 2 : 3) : quad ? 2 : iso ? 0 : 1;
    for (uint32_t c = 0; c < 4; ++c) at[c] = static_cast<uint8_t>(c >= n ? 4 : iso ? 2 + c : outer || quad ? 3 - c : 0);
    return outer || !quad;
}

// Message of rows GRFs after a header for two accesses, of one entry or of one each; mask: dwords of both
Opnd Isel::patch_msg(uint32_t rows, Opnd handle, const Opnd* off, uint32_t mask, bool last) {
    const Opnd msg = payload(1 + rows, last);
    msg_header(msg, imm(0, Type::kUD));
    auto both = [&](uint32_t dw, Opnd v) {
        if (v.r.is_grf() && v.r.hstride) v.r = region(v.r, 4, 1, 0);
        VInst& i = width(emit(Op::kMov, Opnd{grf(0, Type::kUD, dw * 4), msg.v}, v), 2);
        i.i.nomask = i.partial = true;
    };
    both(0, handle);
    if (off) both(3, *off);
    once(emit(Op::kMov, Opnd{grf(0, Type::kUD, 20), msg.v}, imm(mask << 8, Type::kUD))).partial = true;
    return msg;
}

// Vec4 of an entry for each invocation or vertex
Opnd Isel::read_vec4(Opnd handle, uint32_t at, const Opnd* off) {
    UrbVec4Msg u;
    u.read = u.oword = true, u.per_slot = off, u.offset = at;
    const Opnd msg = patch_msg(0, handle, off, 0xff, false);
    return send(urb_vec4(u, g), msg, 1, 1, true);
}

Opnd Isel::vertex_handle(uint32_t k) const {
    if (g.vec4_dispatch) return {scalar(grf(gs.vertices + k / 8, Type::kUD, k % 8 * 4)), kNoV};
    Opnd o;
    return o.r = grf(gs.vertices + k, Type::kUD), o;
}

// g0 header, eight URB handles of input vertices to a GRF, push constants. These start behind the registers for all 32 handles:
// the PRM has the second one "when ICP Count >7", which leaves 8 open.
const char* Isel::hs_vec4_prologue() {
    tess.domain = o.domain, tess.fix = o.domain == S::Domain::kQuads && o.spacing == S::Spacing::kEqual;
    p.patch.vertices = m.patch_vertices, p.gs_invocations = (m.patch_vertices + 1u) / 2;
    for (uint32_t i = 0; i < m.outputs.size(); ++i) {
        const S::Io& io = m.outputs[i];
        if (io.sem == S::Sem::kTessOuter || io.sem == S::Sem::kTessInner) {
            uint8_t at[4];
            level_place(io.sem, at);
            bool own = tess.fix && io.sem == S::Sem::kTessInner;
            for (const S::Inst& x : m.code)
                for (uint32_t c = 0; x.dst.file == S::File::kOutput && x.dst.index == i && c < 4; ++c)
                    own |= x.dst.mask >> c & 1 && at[c] > 3;
            if (!own) continue;
        }
        (S::patch_io(io.sem) ? p.patch.patch : p.patch.vertex).push({io.sem, io.index});
    }
    if (p.patch.patch.failed() || p.patch.vertex.failed()) return "out of memory";
    if (p.patch.owords() > kMaxPatchOwords) return "control shader output exceeds a URB entry";
    p.gs_entry_rows = (p.patch.owords() + 3) / 4;
    tess.layout = &p.patch, tess.patch = one(phys(0, Type::kUD));
    gs.vertices = 1;
    p.grf_start = push_base = gs.vertices + kHandleRegs;
    payload_end = push_base + p.push_regs;
    live_vec4(false);

    // The instance is in bits 23:17 of g0.2
    const Opnd id = vtmp(Type::kUD), half = vreg(new_v(1), Type::kUW), first = vtmp(Type::kUD);
    width(emit(Op::kMov, half, imm(0x11110000u, Type::kUV)), 8).i.nomask = true;
    emit(Op::kShr, first, Opnd{scalar(grf(0, Type::kUD, 8)), kNoV}, imm(16, Type::kUD)).i.nomask = true;
    emit(Op::kAnd, first, first, imm(0xfe, Type::kUD)).i.nomask = true;
    emit(Op::kAdd, id, first, half).i.nomask = true;
    if (m.patch_vertices % 2) { // the last instance has one invocation, dispatched like two
        cmp(kCmL, id, imm(m.patch_vertices, Type::kUD));
        emit(Op::kIf, Opnd{null_reg(Type::kD), kNoV}).i.pred = kPredNormal;
        ++top_guards;
    }
    for (size_t i = 0; i < m.inputs.size(); ++i) {
        const S::Sem s = m.inputs[i].sem;
        Opnd v;
        if (s == S::Sem::kInvocationId) v = id;
        else if (s == S::Sem::kPatchVertices) v = imm(o.patch_vertices, Type::kUD);
        else if (s == S::Sem::kPrimitiveId) v = Opnd{scalar(grf(0, Type::kUD, 4)), kNoV}, p.gs_prim_id = true;
        else continue;
        for (uint32_t c = 0; c < 4; ++c) in[i * 4 + c] = v;
    }
    return hs_ids(id);
}

void Isel::patch_read_vec4(const S::Io& io, const S::Src& s, Opnd c[4]) {
    for (uint32_t k = 0; k < 4; ++k) c[k] = imm(0, Type::kUD);
    uint8_t place[4] = {0, 1, 2, 3};
    uint32_t at = patch_slot(io);
    const bool whole = S::patch_io(io.sem), rel = !whole && s.rel != S::kNoRel;
    if (at == kNoV && (io.sem == S::Sem::kTessOuter || io.sem == S::Sem::kTessInner)) at = level_place(io.sem, place);
    if (at == kNoV || (!whole && s.buf >= tess.layout->vertices)) return;
    if (!whole && !rel) at += s.buf * static_cast<uint32_t>(tess.layout->vertex.size());
    if (m.stage == S::Stage::kTessEval && !rel && at < p.urb_read_regs * 2) {
        const uint32_t nr = push_base + p.push_regs + at / 2;
        for (uint32_t k = 0; k < 4; ++k)
            if (place[k] < 4) c[k] = Opnd{scalar(grf(nr, Type::kUD, at % 2 * 16 + place[k] * 4)), kNoV};
        return;
    }
    Opnd off;
    if (rel) off = vertex_offset(s);
    const Opnd r = read_vec4(tess.patch, at, rel ? &off : nullptr);
    if (m.stage == S::Stage::kTessCtrl) code.back().order = kOrderRead;
    for (uint32_t k = 0; k < 4; ++k)
        if (place[k] < 4) emit(Op::kMov, c[k] = vtmp(Type::kUD), quads(r, place[k]));
}

void Isel::vertex_read_vec4(Opnd handle, GsVertexIn& e) {
    for (Opnd& c : e.c) c = imm(0, Type::kUD);
    const uint32_t slot = gs_slot(m.inputs[e.input]);
    if (slot == kNoV) return;
    const Opnd r = read_vec4(handle, slot, nullptr);
    for (uint32_t c = 0; c < (slot ? 4 : 1); ++c)
        emit(Op::kMov, e.c[c] = vtmp(Type::kUD), quads(r, slot ? c : 3)); // 3: point size
}

void Isel::hs_store_vec4(const S::Dst& d) {
    const S::Io& io = m.outputs[d.index];
    const bool off = !S::patch_io(io.sem) && tess.own.v != kNoV;
    auto write = [&](uint32_t at, const uint8_t place[4]) {
        uint32_t mask = 0;
        Opnd v[4] = {imm(0, Type::kUD), imm(0, Type::kUD), imm(0, Type::kUD), imm(0, Type::kUD)};
        for (uint32_t c = 0; c < 4; ++c)
            if (d.mask >> c & 1 && place[c] < 4) mask |= 0x11u << place[c], v[place[c]] = vreg(out_v(d.index, c), Type::kUD);
        if (!mask) return;
        UrbVec4Msg u;
        u.oword = true, u.per_slot = off, u.offset = at;
        const Opnd msg = patch_msg(1, tess.patch, off ? &tess.own : nullptr, mask, false);
        urb_row_vec4(msg, 1, v);
        send(urb_vec4(u, g), msg, 2, 0, true);
    };
    static constexpr uint8_t kSame[4] = {0, 1, 2, 3};
    if (io.sem == S::Sem::kTessOuter || io.sem == S::Sem::kTessInner) {
        uint8_t place[4];
        const uint32_t at = level_place(io.sem, place);
        write(at, place);
    }
    if (const uint32_t at = patch_slot(io); at != kNoV) write(at, kSame);
}

// Atomic operation on the semaphore of the patch, whose index in g0.2 goes into the message descriptor
Opnd Isel::semaphore(Urb op) {
    const Opnd msg = payload(1), index = vtmp(Type::kUD), g02{scalar(grf(0, Type::kUD, 8)), kNoV};
    msg_header(msg, imm(0, Type::kUD)); // the value of a MOV is dword 2
    once(emit(Op::kAnd, msg, g02, imm(0x1fff, Type::kUD))).partial = true;
    once(emit(Op::kShr, index, g02, imm(24, Type::kUD)));
    once(emit(Op::kShl, index, one(index), imm(kUrbAtomicIndexShift, Type::kUD)));
    const uint32_t rlen = op != Urb::kAtomicMov;
    const Msg d = urb_atomic(op, g);
    Inst i;
    if (!set_msg(i, d, 1, 0, rlen, true, g)) fail(d.err ? d.err : "message length");
    once(emit(Op::kOr, Opnd{scalar(arf(kArfAddr, Type::kUD)), kNoV}, one(index), imm(i.desc, Type::kUD))).order = kOrderWrite;
    const Opnd r = send(d, msg, 1, rlen, true);
    code.back().i.desc_reg = code.back().i.nomask = true, code.back().order = kOrderWrite;
    return r;
}

// The hardware tessellates edges wrongly when all factors of one direction are 1: inner ones are 2 if any is above 1
void Isel::hs_fix_levels() {
    UrbVec4Msg u;
    u.read = u.single = true;
    const Opnd r = typed(send(urb_vec4(u, g), patch_msg(0, tess.patch, nullptr, 0xff, false), 1, 1, true), Type::kF);
    code.back().order = kOrderWrite;
    auto level = [&](uint32_t dw) { return Opnd{scalar(offset(r.r, dw * 4)), r.v}; };
    const Opnd most = vtmp(Type::kF);
    emit(Op::kMov, most, level(2));
    for (uint32_t dw = 3; dw < 8; ++dw) emit(Op::kSel, most, most, level(dw)).i.cmod = kCmGe;
    Opnd v[2];
    for (uint32_t k = 0; k < 2; ++k) emit(Op::kSel, v[k] = vtmp(Type::kF), level(2 + k), Opnd{imm_f(2.0f), kNoV}).i.cmod = kCmGe;
    const Opnd msg = patch_msg(1, tess.patch, nullptr, 0x0c, false);
    msg_mov(msg, 1, imm(0, Type::kUD));
    for (uint32_t k = 0; k < 2; ++k) once(emit(Op::kMov, Opnd{grf(1, Type::kF, (2 + k) * 4), msg.v}, one(v[k]))).partial = true;
    cmp(kCmG, most, Opnd{imm_f(1.0f), kNoV});
    u.read = false;
    send(urb_vec4(u, g), msg, 2, 0, true);
    code.back().i.pred = kPredNormal;
}

void Isel::hs_end_vec4() {
    const Opnd none{null_reg(Type::kD), kNoV};
    const bool many = p.gs_invocations > 1;
    if (many) {
        const Opnd before = semaphore(Urb::kAtomicInc);
        cmp(kCmZ, one(before), imm(p.gs_invocations - 1, Type::kUD));
        emit(Op::kIf, none).i.pred = kPredNormal;
    }
    if (tess.fix) hs_fix_levels();
    for (uint32_t k = 0; k < o.patch_vertices; k += 2) {
        UrbVec4Msg u;
        u.read = u.oword = u.complete = true, u.single = k + 1 == o.patch_vertices;
        const Opnd msg = patch_msg(0, vertex_handle(k), nullptr, 0xff, false);
        if (!u.single) once(emit(Op::kMov, Opnd{grf(0, Type::kUD, 4), msg.v}, vertex_handle(k + 1))).partial = true;
        send(urb_vec4(u, g), msg, 1, 0, true);
    }
    if (many) {
        semaphore(Urb::kAtomicMov);
        emit(Op::kEndif, none);
    }
    // The thread ends with a write, here of the reserved dwords of the patch header
    const uint32_t zero = tess.domain == S::Domain::kQuads ? 0x03 : tess.domain == S::Domain::kTriangles ? 0x0f : 0x3f;
    UrbVec4Msg u;
    u.single = true;
    const Opnd msg = patch_msg(1, tess.patch, nullptr, zero, true);
    msg_mov(msg, 1, imm(0, Type::kUD));
    send(urb_vec4(u, g), msg, 2, 0, true);
    code.back().i.eot = true;
}

// g0 header with the URB handles, the coordinates of two vertices with the handle and the id of the patch, push constants, the
// start of the patch
const char* Isel::ds_vec4_prologue() {
    tess.layout = o.prev_patch, tess.domain = m.domain, tess.patch = Opnd{scalar(grf(1, Type::kUD, 12)), kNoV};
    p.grf_start = push_base = 2;
    Vec<GsVertexIn> need;
    if (!fixed_inputs(need)) return "out of memory";
    auto place = [&](const GsVertexIn& e) {
        const S::Io& io = m.inputs[e.input];
        uint8_t comps[4];
        const uint32_t s = patch_slot(io);
        if (s == kNoV) return S::patch_io(io.sem) && io.sem != S::Sem::kPatch ? level_place(io.sem, comps) : kNoV;
        return s + (S::patch_io(io.sem) ? 0 : e.vertex * static_cast<uint32_t>(tess.layout->vertex.size()));
    };
    uint32_t far = 0;
    for (const GsVertexIn& e : need)
        if (const uint32_t at = place(e); at != kNoV) {
            if (at >= kMaxPatchRegs * 2) ++far;
            else if (at / 2 >= p.urb_read_regs) p.urb_read_regs = at / 2 + 1;
        }
    payload_end = push_base + p.push_regs + p.urb_read_regs;
    live_vec4(false);
    for (size_t i = 0; i < m.inputs.size(); ++i) {
        const S::Sem s = m.inputs[i].sem;
        for (uint32_t c = 0; c < 4; ++c) {
            Opnd& v = in[i * 4 + c];
            if (s == S::Sem::kTessCoord && c < (m.domain == S::Domain::kTriangles ? 3 : 2))
                emit(Op::kMov, v = vtmp(Type::kUD), quads(phys(1, Type::kUD), c));
            else if (s == S::Sem::kPatchVertices) v = imm(o.prev_patch->vertices, Type::kUD);
            else if (s == S::Sem::kPrimitiveId) v = Opnd{scalar(grf(1, Type::kUD, 28)), kNoV}, p.gs_prim_id = true;
        }
    }
    for (GsVertexIn& e : need) {
        const uint32_t at = place(e);
        if (far > kPreload || at == kNoV || at < p.urb_read_regs * 2) continue;
        S::Src s;
        s.buf = static_cast<uint16_t>(e.vertex);
        patch_read_vec4(m.inputs[e.input], s, e.c);
        if (!gs.in.push(e)) return "out of memory";
    }
    return err;
}

} // namespace fb::xe::eu::cg
