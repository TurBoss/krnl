// GLSL lowering: structured control flow, stage I/O prologue/epilogue and entry points
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "core/shader/glsl/lower_internal.h"

namespace gpu::shader::glsl {
namespace {

// Statement whose end is never reached
bool terminates(const Shader& sh, uint32_t id) {
    if (id == kNone) return false;
    const Node& n = sh.nodes[id];
    switch (n.kind) {
    case NK::kBreak: case NK::kCont: case NK::kReturn: case NK::kDiscard: return true;
    case NK::kBlock: return n.c && terminates(sh, list_at(sh, n, n.c - 1));
    case NK::kIf: return terminates(sh, n.b) && terminates(sh, n.c);
    default: return false;
    }
}

// A break of the enclosing switch that has statements after it
bool early_break(const Shader& sh, uint32_t id, bool tail) {
    if (id == kNone) return false;
    const Node& n = sh.nodes[id];
    switch (n.kind) {
    case NK::kBreak: return !tail;
    case NK::kBlock:
        for (uint32_t i = 0; i < n.c; ++i)
            if (early_break(sh, list_at(sh, n, i), tail && i + 1 == n.c)) return true;
        return false;
    case NK::kIf: return early_break(sh, n.b, tail) || early_break(sh, n.c, tail);
    default: return false;
    }
}

// End of the labels and of the statements of the switch section starting at item i
void section(const Shader& sh, const Node& n, uint32_t i, uint32_t& body, uint32_t& end) {
    auto label = [&](uint32_t k) { return sh.nodes[list_at(sh, n, k)].kind == NK::kCase; };
    for (body = i; body < n.c && label(body);) ++body;
    for (end = body; end < n.c && !label(end);) ++end;
}

// No section falls through into the next and all breaks end their section: the switch is a chain of ifs
bool is_chain(const Shader& sh, const Node& n) {
    for (uint32_t i = 0, body, end; i < n.c; i = end) {
        section(sh, n, i, body, end);
        for (uint32_t k = body; k < end; ++k)
            if (early_break(sh, list_at(sh, n, k), k + 1 == end)) return false;
        if (end < n.c && !terminates(sh, list_at(sh, n, end - 1))) return false;
    }
    return true;
}

// Returns outside tail position need a wrapper loop to jump out of an inlined body
void scan_returns(const Shader& sh, uint32_t id, bool tail, bool& nontail) {
    if (id == kNone) return;
    const Node& n = sh.nodes[id];
    switch (n.kind) {
    case NK::kReturn:
        if (!tail) nontail = true;
        break;
    case NK::kBlock:
        for (uint32_t i = 0; i < n.c; ++i) scan_returns(sh, list_at(sh, n, i), tail && i + 1 == n.c, nontail);
        break;
    case NK::kIf:
        scan_returns(sh, n.b, tail, nontail);
        scan_returns(sh, n.c, tail, nontail);
        break;
    case NK::kFor: scan_returns(sh, n.d, false, nontail); break;
    case NK::kDo: scan_returns(sh, n.a, false, nontail); break;
    case NK::kSwitch: {
        const bool chain = tail && is_chain(sh, n);
        for (uint32_t i = 0, body, end; i < n.c; i = end) {
            section(sh, n, i, body, end);
            for (uint32_t k = body; k < end; ++k) scan_returns(sh, list_at(sh, n, k), chain && k + 1 == end, nontail);
        }
        break;
    }
    default: break;
    }
}

bool has_continue(const Shader& sh, uint32_t id) {
    if (id == kNone) return false;
    const Node& n = sh.nodes[id];
    switch (n.kind) {
    case NK::kCont: return true;
    case NK::kBlock: case NK::kSwitch:
        for (uint32_t i = 0; i < n.c; ++i)
            if (has_continue(sh, list_at(sh, n, i))) return true;
        return false;
    case NK::kIf: return has_continue(sh, n.b) || has_continue(sh, n.c);
    default: return false;
    }
}

} // namespace

void Lower::inline_body(uint32_t body, const Val* retv) {
    if (m.code.size() > kMaxCode) return fail("shader exceeds the instruction limit after inlining its functions");
    FnCtx c;
    if (retv) c.ret = *retv, c.has_ret = true;
    bool nontail = false;
    scan_returns(sh, body, true, nontail);
    c.wrapper = nontail;
    c.depth = loop_depth;
    if (c.wrapper) {
        Val f = tmp(mk(Base::kBool));
        emit(Op::kMov, dst(f, 0, 1), src(iimm(0)));
        c.flag = f.index;
        emit(Op::kLoop, {});
    }
    fns.push(c);
    stmt(body, true);
    fns.pop();
    if (c.wrapper) {
        emit(Op::kBreak, {});
        emit(Op::kEndLoop, {});
    }
}

void Lower::ret(const Node& n, bool tail) {
    // Calls in the expression may grow fns
    if (n.a != kNone && fns.back().has_ret) {
        const Val v = load(expr(n.a));
        store(fns.back().ret, v);
    }
    if (tail) return;
    FnCtx& c = fns.back();
    if (loop_depth > c.depth) {
        emit(Op::kMov, dst(Val{.t = mk(Base::kBool), .file = File::kTemp, .index = c.flag}, 0, 1), src(iimm(-1)));
        ++c.loop_returns;
    }
    emit(Op::kBreak, {});
}

// After a loop: leave the inlined function if a return inside requested it
void Lower::check_return(uint32_t returns) {
    if (fns.empty() || fns.back().loop_returns == returns || loop_depth < fns.back().depth) return;
    emit(Op::kIf, {}, src(Val{.t = mk(Base::kBool), .file = File::kTemp, .swz = swz_rep(0), .index = fns.back().flag}));
    emit(Op::kBreak, {});
    emit(Op::kEndIf, {});
}

// continue, leaving the switch statements between it and its loop
void Lower::cont() {
    size_t k = ctl.size();
    while (k && ctl[k - 1].kind == Ctl::kChain) --k;
    if (!k || ctl[k - 1].kind == Ctl::kLoop) {
        emit(Op::kCont, {});
        return;
    }
    emit(Op::kMov, dst(Val{.t = mk(Base::kBool), .file = File::kTemp, .index = ctl[k - 1].cont}, 0, 1), src(iimm(-1)));
    emit(Op::kBreak, {});
}

void Lower::switch_stmt(const Node& n, bool tail) {
    const Val s = materialize(load(expr(n.a)));
    auto match = [&](uint32_t label) { return alu(Op::kIEq, mk(Base::kBool), s, constant(sh.nodes[sh.nodes[label].a])); };
    // True if no label of the switch equals the selector; kNone without a default label
    Val dflt;
    for (uint32_t i = 0; i < n.c; ++i) {
        const Node& l = sh.nodes[list_at(sh, n, i)];
        if (l.kind == NK::kCase && l.a == kNone) dflt.file = File::kTemp;
    }
    if (dflt.file != File::kNone) {
        Val any;
        for (uint32_t i = 0; i < n.c; ++i) {
            const uint32_t l = list_at(sh, n, i);
            if (sh.nodes[l].kind != NK::kCase || sh.nodes[l].a == kNone) continue;
            any = any.file == File::kNone ? match(l) : alu(Op::kOr, any.t, any, match(l));
        }
        dflt = any.file == File::kNone ? materialize(uimm(0xffffffffu, mk(Base::kBool))) : alu(Op::kNot, any.t, any);
    }
    auto cond = [&](uint32_t i, uint32_t body) {
        Val c;
        for (; i < body; ++i) {
            const uint32_t l = list_at(sh, n, i);
            const Val e = sh.nodes[l].a == kNone ? dflt : match(l);
            c = c.file == File::kNone ? e : alu(Op::kOr, e.t, c, e);
        }
        return c;
    };
    if (is_chain(sh, n)) {
        ctl.push({Ctl::kChain, kNone});
        for (uint32_t i = 0, body, end; i < n.c && ok; i = end) {
            section(sh, n, i, body, end);
            emit(Op::kIf, {}, src(bcast(cond(i, body), 4)));
            for (uint32_t k = body; k < end; ++k) stmt(list_at(sh, n, k), tail && k + 1 == end);
            emit(Op::kEndIf, {});
        }
        ctl.pop();
        return;
    }
    // LOOP { fall |= match; if (fall) { section } ... BREAK }
    Val fall = tmp(mk(Base::kBool)), again;
    emit(Op::kMov, dst(fall, 0, 1), src(iimm(0)));
    Ctl c{Ctl::kSwitchLoop, kNone};
    bool has = false;
    for (uint32_t i = 0; i < n.c; ++i) has |= has_continue(sh, list_at(sh, n, i));
    if (has) {
        again = tmp(mk(Base::kBool)), c.cont = again.index;
        emit(Op::kMov, dst(again, 0, 1), src(iimm(0)));
    }
    const uint32_t returns = fns.empty() ? 0 : fns.back().loop_returns;
    emit(Op::kLoop, {});
    ++loop_depth;
    ctl.push(c);
    for (uint32_t i = 0, body, end; i < n.c && ok; i = end) {
        section(sh, n, i, body, end);
        emit(Op::kOr, dst(fall, 0, 1), src(fall), src(cond(i, body)));
        emit(Op::kIf, {}, src(bcast(fall, 4)));
        for (uint32_t k = body; k < end; ++k) stmt(list_at(sh, n, k), false);
        emit(Op::kEndIf, {});
    }
    ctl.pop();
    --loop_depth;
    emit(Op::kBreak, {});
    emit(Op::kEndLoop, {});
    check_return(returns);
    if (has) {
        emit(Op::kIf, {}, src(bcast(again, 4)));
        cont();
        emit(Op::kEndIf, {});
    }
}

// for / while: init; LOOP { [step unless first]; if (!cond) break; body; [step] } with continue-safe stepping
void Lower::loop(const Node& n) {
    if (n.a != kNone) stmt(n.a, false);
    const bool cont = has_continue(sh, n.d);
    const bool step_first = cont && n.c != kNone;
    Val first;
    if (step_first) {
        first = tmp(mk(Base::kBool));
        emit(Op::kMov, dst(first, 0, 1), src(iimm(-1)));
    }
    const uint32_t returns = fns.empty() ? 0 : fns.back().loop_returns;
    emit(Op::kLoop, {});
    ++loop_depth;
    if (step_first) {
        emit(Op::kIf, {}, src(bcast(first, 4)));
        emit(Op::kElse, {});
        expr_void(n.c);
        emit(Op::kEndIf, {});
        emit(Op::kMov, dst(first, 0, 1), src(iimm(0)));
    }
    if (n.b != kNone) {
        Val c;
        if (sh.nodes[n.b].kind == NK::kDecl) {
            stmt(n.b, false);
            c = load(var(sh.nodes[n.b].a));
        } else {
            c = load(expr(n.b));
        }
        if (!(c.file == File::kImm && (c.cv != kNone ? sh.consts[c.cv] : m.imm[c.index * 4]))) {
            emit(Op::kIf, {}, src(bcast(plain(c), 4)));
            emit(Op::kElse, {});
            emit(Op::kBreak, {});
            emit(Op::kEndIf, {});
        }
    }
    ctl.push({Ctl::kLoop, kNone});
    stmt(n.d, false);
    ctl.pop();
    if (!step_first && n.c != kNone) expr_void(n.c);
    --loop_depth;
    emit(Op::kEndLoop, {});
    check_return(returns);
}

void Lower::do_loop(const Node& n) {
    const bool cont = has_continue(sh, n.a);
    Val first;
    if (cont) {
        first = tmp(mk(Base::kBool));
        emit(Op::kMov, dst(first, 0, 1), src(iimm(-1)));
    }
    const uint32_t returns = fns.empty() ? 0 : fns.back().loop_returns;
    emit(Op::kLoop, {});
    ++loop_depth;
    auto test = [&]() {
        const Val c = load(expr(n.b));
        emit(Op::kIf, {}, src(bcast(plain(c), 4)));
        emit(Op::kElse, {});
        emit(Op::kBreak, {});
        emit(Op::kEndIf, {});
    };
    if (cont) {
        emit(Op::kIf, {}, src(bcast(first, 4)));
        emit(Op::kElse, {});
        test();
        emit(Op::kEndIf, {});
        emit(Op::kMov, dst(first, 0, 1), src(iimm(0)));
    }
    ctl.push({Ctl::kLoop, kNone});
    stmt(n.a, false);
    ctl.pop();
    if (!cont) test();
    --loop_depth;
    emit(Op::kEndLoop, {});
    check_return(returns);
}

void Lower::stmt(uint32_t id, bool tail) {
    if (id == kNone || !ok) return;
    const Node n = sh.nodes[id];
    switch (n.kind) {
    case NK::kBlock:
        for (uint32_t i = 0; i < n.c; ++i) stmt(list_at(sh, n, i), tail && i + 1 == n.c);
        break;
    case NK::kDecl: {
        const Type t = eff_type(n.a);
        if (n.b == kNone) {
            bind(n.a, tmp(t));
            break;
        }
        Val v = load(expr(n.b));
        // An array only its constant initializer writes is that constant (GLSL: a read-only value)
        if (v.file == File::kImm && v.cv != kNone && t.arr() && v.t == t && !v.neg && !v.abs && !(uses[n.a].flags & kSymWritten)) {
            bind(n.a, v);
            break;
        }
        bool ident = true;
        if (basic(t))
            for (uint8_t c = 0; c < t.rows; ++c) ident = ident && swz_comp(v.swz, c) == c;
        if (v.fresh && v.file == File::kTemp && !v.neg && !v.abs && v.rel == kNoRel && v.dyn == kNone && ident &&
            v.t == t) {
            bind(n.a, v);
        } else {
            Val d = tmp(t);
            copy(d, v);
            bind(n.a, d);
        }
        break;
    }
    case NK::kExpr: expr_void(n.a); break;
    case NK::kIf: {
        const Val c = load(expr(n.a));
        if (c.file == File::kImm) {
            const uint32_t cv = c.cv != kNone ? sh.consts[c.cv] : m.imm[c.index * 4];
            stmt(cv ? n.b : n.c, tail);
            break;
        }
        emit(Op::kIf, {}, src(bcast(plain(c), 4)));
        stmt(n.b, tail);
        if (n.c != kNone) {
            emit(Op::kElse, {});
            stmt(n.c, tail);
        }
        emit(Op::kEndIf, {});
        break;
    }
    case NK::kFor: loop(n); break;
    case NK::kDo: do_loop(n); break;
    case NK::kSwitch: switch_stmt(n, tail); break;
    case NK::kBreak:
        // Breaks of an if chain end their section, nothing follows
        if (ctl.empty() || ctl.back().kind != Ctl::kChain) emit(Op::kBreak, {});
        break;
    case NK::kCont: cont(); break;
    case NK::kReturn: ret(n, tail); break;
    case NK::kDiscard: emit(Op::kKill, {}); break;
    default: fail("internal error: unexpected statement"); break;
    }
}

// ---- I/O allocation for linked shaders ----

void Lower::prologue() {
    const bool vs = sh.stage != Stage::kFragment && sh.stage != Stage::kCompute; // writes varyings
    const uint32_t ns = static_cast<uint32_t>(sh.syms.size());
    // Attribute inputs in ascending location order: aliased attributes share them and matrices stay contiguous
    if (sh.stage == Stage::kVertex) {
        Vec<uint32_t> locs; // location << 9 | second half of a dvec4 << 8 | component mask
        for (uint32_t i = 0; i < ns; ++i) {
            const Symbol& s = sh.syms[i];
            if (!(uses[i].flags & kSymUsed) || !(s.qual == Qual::kAttribute || s.bi == Bi::kAttrib)) continue;
            const Type t = eff_type(i);
            const uint32_t step = t.regs(); // the second half of a dvec3 or dvec4 has a place of its own
            for (uint32_t k = 0, n = slots(sh, t); k < n; ++k) {
                locs.push((links[i].slot + k / step) << 9 | k % step << 8 | mask_n(t.lanes(k % step)) << links[i].comp);
            }
        }
        for (uint32_t a = 1; a < locs.size(); ++a)
            for (uint32_t b = a; b > 0 && locs[b - 1] > locs[b]; --b) {
                const uint32_t x = locs[b];
                locs[b] = locs[b - 1], locs[b - 1] = x;
            }
        for (uint32_t l : locs) m.input(Sem::kGeneric, attrib_input(l >> 9, l >> 8 & 1), Interp::kSmooth, static_cast<uint8_t>(l & 0xff));
    }
    for (uint32_t i = 0; i < ns && ok; ++i) {
        const Symbol& s = sh.syms[i];
        const bool user_var = s.qual == Qual::kVarying && s.bi == Bi::kNone;
        // Outputs written only in unreachable functions still feed the fragment shader's input
        const bool unwritten = vs && user_var && links[i].slot != kNone && !(uses[i].flags & kSymWritten);
        if (!(uses[i].flags & kSymUsed || unwritten) || !(s.flags & kSymGlobal || s.flags & kSymBuiltin)) continue;
        if (vertex_qual(s.qual) || patch_qual(s.qual)) {
            if (sh.stage == Stage::kGeometry) geom_in(i);
            else tess_io(i);
            continue;
        }
        const Type t = eff_type(i);
        const uint32_t nslots = slots(sh, t);
        Vec<SlotDesc> sl;
        slot_list(sh, t, sl);
        auto lanes = [&](uint32_t k) { return k < sl.size() ? mask_n(sl[k].n) : kMaskAll; };
        const bool dyn = uses[i].flags & kSymDynIndex;
        Val v;
        v.t = t;
        if (vs && links[i].aligned && s.qual == Qual::kAttribute) {
            v = tmp(t);
            if (dyn) declare_array(v.index);
            bind(i, v);
            packed_io(i, v, false);
            continue;
        }
        if (vs && (s.qual == Qual::kAttribute || s.bi == Bi::kAttrib)) {
            const uint32_t loc = links[i].slot;
            v.file = File::kInput;
            for (uint32_t k = 0; k < nslots; ++k) {
                const uint32_t step = t.regs();
                const uint32_t idx = m.input(Sem::kGeneric, attrib_input(loc + k / step, k % step), Interp::kSmooth, lanes(k));
                if (!k) v.index = idx;
                else if (idx != v.index + k) fail("internal error: attribute inputs not contiguous");
            }
            bind(i, v);
            continue;
        }
        if (is_distance(s.bi)) {
            dist_in(i, t);
            continue;
        }
        const bool frag_out = s.qual == Qual::kFragOut && s.bi == Bi::kNone;
        const bool special = s.bi != Bi::kNone && s.bi != Bi::kState && s.bi != Bi::kDrawParam && s.bi != Bi::kAttrib && s.bi != Bi::kClipVertex;
        if (!user_var && !frag_out && !special) continue;
        if (user_var && links[i].slot == kNone) {
            if (!vs) {
                // No producer (fixed-function vertex stage): the value is undefined, read zero
                Val z = tmp(t);
                if (dyn) declare_array(z.index);
                for (uint32_t k = 0; k < nslots; ++k) emit(Op::kMov, dst(z, k, lanes(k)), src(fimm(0.0f)));
                bind(i, z);
            }
            continue;
        }
        if ((user_var || frag_out) && links[i].packed) {
            v = tmp(t);
            if (dyn) declare_array(v.index);
            bind(i, v);
            if (frag_out) continue;
            if (!vs) packed_io(i, v, false);
            else if (unwritten)
                for (uint32_t k = 0; k < nslots; ++k) emit(Op::kMov, dst(v, k, lanes(k)), src(fimm(0.0f)));
            continue;
        }
        uint8_t sidx = 0;
        const Sem sem = user_var ? Sem::kGeneric : frag_out ? (links[i].index ? Sem::kColor1 : Sem::kColor) : out_sem(s.bi, sidx);
        const uint32_t base = user_var || frag_out ? links[i].slot : sidx;
        const Interp ip = s.flags & kSymFlat || s.bi == Bi::kPrimitiveId || s.bi == Bi::kLayer || s.bi == Bi::kViewport || s.bi == Bi::kSampleId || s.bi == Bi::kSamplePos || sh.stage == Stage::kCompute ? Interp::kFlat : s.flags & kSymNoPersp ? Interp::kNoPerspective : Interp::kSmooth;
        const bool output = (vs && s.bi != Bi::kInstanceId && s.bi != Bi::kVertexId && s.bi != Bi::kPrimitiveIdIn && s.bi != Bi::kInvocationId && s.bi != Bi::kPatchVertices && s.bi != Bi::kTessCoord) || frag_out || s.bi == Bi::kFragColor || s.bi == Bi::kFragData || s.bi == Bi::kFragDepth ||
                            s.bi == Bi::kSampleMask;
        uint32_t first = 0;
        for (uint32_t k = 0; k < nslots; ++k) {
            uint32_t idx;
            if (output) {
                idx = m.output(sem, static_cast<uint8_t>(base + k), lanes(k));
            } else {
                idx = m.input(sem, static_cast<uint8_t>(base + k), ip, lanes(k));
                if (s.flags & kSymCentroid) m.inputs[idx].centroid = true;
                if (s.flags & kSymSample) m.inputs[idx].sample = true;
            }
            if (!k) first = idx;
            else if (idx != first + k) fail("internal error: varying slots not contiguous");
        }
        v.file = output ? File::kOutput : File::kInput, v.index = first;
        if (s.bi == Bi::kFragCoord && (sh.flags & kShPixelInteger)) {
            const Val c = tmp(t);
            emit(Op::kAdd, dst(c, 0, 0xf), src(v), msrc(m.imm_f(-0.5f, -0.5f, 0.0f, 0.0f)));
            bind(i, c);
            continue;
        }
        if (s.bi == Bi::kSamplePos && (sh.flags & kShUpperLeft)) { // the IR has it along the axes of kFragCoord
            const Val c = tmp(t);
            emit(Op::kMul, dst(c, 0, 0x3), src(v), msrc(m.imm_f(1.0f, -1.0f, 0.0f, 0.0f)));
            emit(Op::kAdd, dst(c, 0, 0x3), src(c), msrc(m.imm_f(0.0f, 1.0f, 0.0f, 0.0f)));
            bind(i, c);
            continue;
        }
        if (unwritten)
            for (uint32_t k = 0; k < nslots; ++k) emit(Op::kMov, odst(first + k, lanes(k)), src(fimm(0.0f)));
        if (dyn) {
            Val t2 = tmp(t);
            declare_array(t2.index);
            if (output) shadows.push({t2, first, nslots});
            else copy(t2, v);
            v = t2;
        }
        bind(i, v);
    }
}

// Moves a varying between its temporaries and the components it shares slots with
void Lower::packed_io(uint32_t sym, const Val& v, bool out) {
    const uint16_t f = sh.syms[sym].flags;
    const Interp ip = f & kSymFlat ? Interp::kFlat : f & kSymNoPersp ? Interp::kNoPerspective : Interp::kSmooth;
    const SymLink& l = links[sym];
    const Sem sem = sh.syms[sym].qual != Qual::kFragOut ? Sem::kGeneric : l.index ? Sem::kColor1 : Sem::kColor;
    Vec<SlotDesc> sl;
    slot_list(sh, v.t, sl);
    for (uint32_t k = 0, at = l.slot; k < sl.size(); ++k)
        for (uint8_t c = 0; c < sl[k].n; ++c, ++at) {
            if (l.aligned) at = (l.slot + k) * 4 + l.comp + c;
            const uint8_t slot = static_cast<uint8_t>(at / 4), bit = static_cast<uint8_t>(1u << (at & 3));
            const uint32_t idx = out ? m.output(sem, slot, bit) : m.input(sem, slot, ip, bit);
            Io& io = out ? m.outputs[idx] : m.inputs[idx];
            io.mask |= bit, io.centroid = !out && (f & kSymCentroid), io.sample = !out && sh.stage == Stage::kFragment && (f & kSymSample);
            Src s = out ? src(v, k) : Src{};
            if (out) s.swizzle = swz_rep(swz_comp(s.swizzle, c));
            else s.file = File::kInput, s.index = idx, s.swizzle = swz_rep(static_cast<uint8_t>(at & 3));
            emit(Op::kMov, out ? odst(idx, bit) : dst(v, k, static_cast<uint8_t>(1u << c)), s);
        }
}

// Geometry shader input: every vertex has the same inputs, whose number and component layout the linker chose
void Lower::geom_in(uint32_t i) {
    const Symbol& s = sh.syms[i];
    const Type t = eff_type(i), e = t.elem();
    Vec<SlotDesc> sl;
    slot_list(sh, e, sl);
    const uint32_t nv = static_cast<uint32_t>(t.length() > 0 ? t.length() : 1), n = static_cast<uint32_t>(sl.size());
    const bool clip = is_distance(s.bi), user = s.bi == Bi::kNone || s.bi == Bi::kClipVertex;
    if ((user || clip) && (links[i].slot == kNone || links[i].packed || clip)) {
        // One element after the other from the components it shares slots with, zero without a producer
        const Val a = tmp(t);
        declare_array(a.index);
        uint32_t at = links[i].slot;
        for (uint32_t k = 0; k < n; ++k)
            for (uint8_t c = 0; c < sl[k].n; ++c) {
                const uint32_t comp = clip ? at * 4 + k : links[i].aligned ? (links[i].slot + k) * 4 + links[i].comp + c : at;
                if (!clip && at != kNone) ++at;
                const uint8_t bit = static_cast<uint8_t>(1u << (comp & 3));
                const uint32_t idx = links[i].slot == kNone ? 0 : m.input(Sem::kGeneric, static_cast<uint8_t>(comp / 4), Interp::kSmooth, bit);
                if (links[i].slot != kNone) m.inputs[idx].mask |= bit;
                for (uint32_t v = 0; v < nv; ++v)
                    emit(Op::kMov, dst(a, v * n + k, static_cast<uint8_t>(1u << c)),
                         links[i].slot == kNone ? src(fimm(0.0f)) : gsrc(v, idx, swz_rep(static_cast<uint8_t>(comp & 3))));
            }
        bind(i, a);
        return;
    }
    uint8_t sidx = 0;
    const Sem sem = user ? Sem::kGeneric : out_sem(s.bi, sidx);
    Val v;
    v.t = t, v.file = File::kInput, v.vtx = n ? n : 1;
    for (uint32_t k = 0; k < n; ++k) {
        const uint32_t idx = m.input(sem, static_cast<uint8_t>((user ? links[i].slot : sidx) + k), Interp::kSmooth, mask_n(sl[k].n));
        if (!k) v.index = idx;
        else if (idx != v.index + k) fail("internal error: geometry shader inputs not contiguous");
    }
    bind(i, v);
}

// Tessellation shader variable of the vertices or the patch: a map from its slots to registers
void Lower::tess_io(uint32_t i) {
    const Symbol& s = sh.syms[i];
    const SymLink& l = links[i];
    const bool vertex = vertex_qual(s.qual), patch = patch_qual(s.qual), out = s.qual == Qual::kVertOut || s.qual == Qual::kPatchOut;
    const bool dist = is_distance(s.bi), user = s.bi == Bi::kNone || s.bi == Bi::kClipVertex || s.bi == Bi::kBoundingBox;
    const bool level = s.bi == Bi::kTessOuter || s.bi == Bi::kTessInner;
    const Type t = eff_type(i);
    Vec<SlotDesc> sl;
    slot_list(sh, vertex ? t.elem() : t, sl);
    uint8_t sidx = 0;
    const Sem sem = dist || user ? (patch ? Sem::kPatch : Sem::kGeneric) : out_sem(s.bi, sidx);
    Val v;
    v.t = t, v.mem = Val::kIoMem, v.file = out ? File::kOutput : File::kInput, v.index = static_cast<uint32_t>(iomap.size());
    if (vertex) v.vtx = sl.empty() ? 1 : static_cast<uint32_t>(sl.size());
    for (uint32_t k = 0; k < sl.size(); ++k) {
        IoSlot x;
        x.n = sl[k].n, x.comp = dist || level ? static_cast<uint8_t>(k & 3) : user ? l.comp : uint8_t{0};
        const uint32_t at = (user || dist ? l.slot : sidx) + (dist || level ? k / 4 : k);
        if (!(user || dist) || l.slot != kNone) {
            const uint8_t mask = static_cast<uint8_t>(mask_n(x.n) << x.comp);
            x.reg = out ? m.output(sem, static_cast<uint8_t>(at), mask) : m.input(sem, static_cast<uint8_t>(at), Interp::kSmooth, mask);
            (out ? m.outputs[x.reg] : m.inputs[x.reg]).mask |= mask;
        }
        iomap.push(x);
    }
    bind(i, v);
}

// gl_ClipDistance and gl_CullDistance live in temp arrays; the fragment shader fills them from the packed varyings
void Lower::dist_in(uint32_t sym, const Type& t) {
    Val a = tmp(t);
    declare_array(a.index);
    bind(sym, a);
    if (sh.stage != Stage::kFragment) return;
    const uint32_t n = static_cast<uint32_t>(t.array);
    for (uint32_t k = 0; k < n; ++k) {
        Val in = fimm(0.0f);
        if (links[sym].slot != kNone) {
            const uint32_t left = n - (k & ~3u);
            const uint32_t idx = m.input(Sem::kGeneric, static_cast<uint8_t>(links[sym].slot + k / 4), Interp::kSmooth,
                                         mask_n(static_cast<uint8_t>(left > 4 ? 4 : left)));
            in = Val{.t = mk(Base::kFloat), .file = File::kInput, .swz = swz_rep(static_cast<uint8_t>(k & 3)), .index = idx};
        }
        emit(Op::kMov, dst(a, k, 1), src(in));
    }
}

void Lower::epilogue() {
    for (const Shadow& s : shadows)
        for (uint32_t k = 0; k < s.slots; ++k) emit(Op::kMov, odst(s.out + k, m.outputs[s.out + k].mask), src(s.tmp, k));
    for (uint32_t i = sh.prelude_syms; links && i < sh.syms.size(); ++i)
        if (links[i].packed && sh.syms[i].qual == Qual::kFragOut) packed_io(i, var(i), true);
    if (sh.stage == Stage::kFragment || sh.stage == Stage::kCompute || sh.stage == Stage::kTessCtrl) return;
    // Two-sided colour selection needs both faces; the one the shader leaves out is undefined
    for (uint32_t i = 0, n = static_cast<uint32_t>(m.outputs.size()); i < n; ++i) {
        if (m.outputs[i].sem != Sem::kBackColor) continue;
        const uint32_t f = m.output(Sem::kColor, m.outputs[i].index);
        if (f >= n) emit(Op::kMov, odst(f), src(fimm(0.0f)));
    }
    for (uint32_t i = sh.prelude_syms; links && i < sh.syms.size(); ++i)
        if (links[i].packed && sh.syms[i].qual == Qual::kVarying) packed_io(i, var(i), true);
    for (uint32_t i = 0; i < sh.prelude_syms; ++i) {
        if (is_distance(sh.syms[i].bi) && (uses[i].flags & kSymWritten)) {
            const Sem sem = sh.syms[i].bi == Bi::kClipDistance ? Sem::kClipDist : Sem::kCullDist;
            const Val a = var(i);
            const uint32_t n = static_cast<uint32_t>(a.t.array);
            for (uint32_t k = 0; k < n; ++k) {
                Val e = a;
                static_index(e, k);
                const uint32_t left = n - (k & ~3u);
                const uint8_t lanes = mask_n(static_cast<uint8_t>(left > 4 ? 4 : left)), bit = static_cast<uint8_t>(1u << (k & 3));
                if (clip_out) emit(Op::kMov, odst(m.output(sem, static_cast<uint8_t>(k / 4), lanes), bit), src(bcast(e, 4)));
                if (links[i].slot == kNone) continue;
                const uint8_t slot = static_cast<uint8_t>(links[i].slot + k / 4);
                emit(Op::kMov, odst(m.output(Sem::kGeneric, slot, lanes), bit), src(bcast(e, 4)));
            }
        }
        if (sh.syms[i].bi != Bi::kClipVertex || !(uses[i].flags & kSymWritten)) continue;
        const Val cv = var(i);
        if (links && links[i].slot != kNone) // captured by transform feedback
            emit(Op::kMov, odst(m.output(Sem::kGeneric, static_cast<uint8_t>(links[i].slot))), src(cv));
        if (!clip_out) continue;
        Val planes = sym_by_name("gl_ClipPlane");
        const uint32_t np = planes.t.array > 8 ? 8 : static_cast<uint32_t>(planes.t.array);
        const uint32_t o0 = m.output(Sem::kClipDist, 0), o1 = np > 4 ? m.output(Sem::kClipDist, 1) : 0;
        for (uint32_t p = 0; p < np; ++p) {
            Val pl = planes;
            static_index(pl, p);
            emit(Op::kDp4, odst(p < 4 ? o0 : o1, static_cast<uint8_t>(1u << (p & 3))), src(cv), src(pl));
        }
    }
}

bool Lower::run(LowerIn& in) {
    links = in.links;
    log = in.log;
    cbuf_vec4s = in.cbuf_vec4s;
    const_data = &in.const_data, max_vec4s = sh.opt.max_uniform_vec4s;
    sampler_lod = in.sampler_lod, sbuf_size = in.sbuf_size, image_size = in.image_size, tex_samples = in.tex_samples;
    for (uint32_t k = 0; k < 3 && sh.stage == Stage::kCompute; ++k) m.local_size[k] = sh.local_size[k];
    halves = in.halves, need = in.need, clip_out = !in.need;
    m.gs_in = sh.gs_in, m.gs_out = sh.gs_out, m.gs_max_vertices = static_cast<uint16_t>(sh.gs_max_vertices == kNoSlot ? 0 : sh.gs_max_vertices);
    m.gs_invocations = static_cast<uint8_t>(sh.gs_invocations == kNoSlot ? 1 : sh.gs_invocations);
    m.patch_vertices = static_cast<uint8_t>(sh.patch_vertices == kNoSlot ? 0 : sh.patch_vertices);
    m.domain = sh.domain, m.spacing = sh.spacing, m.ccw = sh.ccw, m.point_mode = sh.point_mode;
    m.stage = sh.stage;
    vars.resize(sh.syms.size());
    bound.resize(sh.syms.size());
    Vec<uint8_t> fu;
    collect_uses(sh, uses, fu);
    if (cbuf_vec4s) m.cbuf(0, cbuf_vec4s);
    prologue();
    for (uint32_t d : sh.inits) stmt(d, false);
    if (sh.main == kNone || sh.fns[sh.main].body == kNone) {
        fail("missing main() function");
        return false;
    }
    inline_body(sh.fns[sh.main].body, nullptr);
    if (m.stage != Stage::kGeometry) epilogue(); // EmitVertex() did
    if (!const_data->empty()) {
        const uint32_t n = cbuf_vec4s + static_cast<uint32_t>(const_data->size() / 4);
        bool had = false;
        for (ConstBuf& c : m.cbufs)
            if (c.binding == 0) c.vec4s = n, had = true;
        if (!had) m.cbuf(0, n);
    }
    for (size_t k = 0; need && k < need->size(); ++k) {
        const Io& io = (*need)[k];
        const uint32_t had = static_cast<uint32_t>(m.outputs.size());
        if (prim_input(io.sem) ? io.sem != Sem::kPatch || m.stage != Stage::kTessCtrl : io.sem == Sem::kLayer || io.sem == Sem::kViewport) continue; // 0 when not written
        if (m.output(io.sem, io.index, io.mask) == had) emit(Op::kMov, odst(had, io.mask), src(fimm(0.0f)));
    }
    if (m.stage == Stage::kFragment) {
        m.early_depth = early_tests(m, sh.flags & kShEarlyTests);
        m.color0_all = (sh.flags & kShFragColor) != 0;
    }
    if (m.failed()) fail("out of memory");
    return ok;
}

namespace {

// ---- static use analysis ----

struct UseWalk {
    const Shader& sh;
    Vec<Use>& u;
    Vec<uint8_t>& fv;

    void mark_name(const char* nm, uint16_t f) {
        for (uint32_t i = 0; i < sh.prelude_syms; ++i)
            if (str_eq(sh.names.str(sh.syms[i].name), nm)) u[i].flags |= f;
    }
    void expr(uint32_t id, bool write) {
        if (id == kNone) return;
        const Node& n = sh.nodes[id];
        switch (n.kind) {
        case NK::kConst: case NK::kIoBlock: return;
        case NK::kVar: u[n.a].flags |= static_cast<uint16_t>(kSymUsed | (write ? kSymWritten : 0)); return;
        case NK::kIndex: {
            uint32_t r = n.a;
            while (sh.nodes[r].kind == NK::kIndex || sh.nodes[r].kind == NK::kField || sh.nodes[r].kind == NK::kSwizzle)
                r = sh.nodes[r].a;
            if (sh.nodes[r].kind == NK::kVar) {
                Use& x = u[sh.nodes[r].a];
                const Symbol& sy = sh.syms[sh.nodes[r].a];
                const Node& in = sh.nodes[n.b];
                const bool vertex = r == n.a && vertex_qual(sy.qual);
                const bool dim = index_depth(sh, n.a) == sized_dim(sh, sy);
                if (vertex) {
                } else if (in.kind != NK::kConst) x.flags |= kSymDynIndex;
                else if (dim && static_cast<int32_t>(sh.consts[in.a]) > x.max_index)
                    x.max_index = static_cast<int32_t>(sh.consts[in.a]);
            }
            expr(n.a, write);
            expr(n.b, false);
            return;
        }
        case NK::kField: case NK::kSwizzle: expr(n.a, write); return;
        case NK::kUnary: expr(n.a, is_incdec(n.op)); return;
        case NK::kAssign: expr(n.a, true), expr(n.b, false); return;
        case NK::kCall: {
            const Function& fn = sh.fns[n.a];
            for (uint32_t i = 0; i < n.c; ++i) {
                const Qual q = sh.syms[sh.lists[fn.params + i]].qual;
                expr(list_at(sh, n, i), q == Qual::kOut || q == Qual::kInout);
            }
            if (!fv[n.a]) {
                fv[n.a] = 1;
                stmt(fn.body);
            }
            return;
        }
        case NK::kIntrin:
            if (static_cast<In>(n.op) == In::kFtransform) {
                mark_name("gl_ModelViewProjectionMatrix", kSymUsed);
                mark_name("gl_Vertex", kSymUsed);
            }
            [[fallthrough]];
        case NK::kCtor:
            for (uint32_t i = 0; i < n.c; ++i)
                expr(list_at(sh, n, i), n.kind == NK::kIntrin && (i >= out_args(static_cast<In>(n.op)) || (!i && is_mem_atomic(static_cast<In>(n.op)))));
            return;
        default: expr(n.a, false), expr(n.b, false), expr(n.c, false); return;
        }
    }
    void stmt(uint32_t id) {
        if (id == kNone) return;
        const Node& n = sh.nodes[id];
        switch (n.kind) {
        case NK::kBlock:
            for (uint32_t i = 0; i < n.c; ++i) stmt(list_at(sh, n, i));
            return;
        case NK::kDecl: expr(n.b, false); return;
        case NK::kExpr: case NK::kReturn: expr(n.a, false); return;
        case NK::kIf: expr(n.a, false), stmt(n.b), stmt(n.c); return;
        case NK::kFor:
            stmt(n.a);
            if (n.b != kNone && sh.nodes[n.b].kind == NK::kDecl) stmt(n.b);
            else expr(n.b, false);
            expr(n.c, false), stmt(n.d);
            return;
        case NK::kDo: stmt(n.a), expr(n.b, false); return;
        case NK::kSwitch:
            expr(n.a, false);
            for (uint32_t i = 0; i < n.c; ++i) stmt(list_at(sh, n, i));
            return;
        default: return;
        }
    }
};

} // namespace

Sem out_sem(Bi bi, uint8_t& idx) {
    idx = 0;
    switch (bi) {
    case Bi::kPosition: return Sem::kPosition;
    case Bi::kPointSize: return Sem::kPointSize;
    case Bi::kFrontColor: return Sem::kColor;
    case Bi::kFrontSecondaryColor: idx = 1; return Sem::kColor;
    case Bi::kBackColor: return Sem::kBackColor;
    case Bi::kBackSecondaryColor: idx = 1; return Sem::kBackColor;
    case Bi::kTexCoord: return Sem::kTexCoord;
    case Bi::kFogFragCoord: return Sem::kFog;
    case Bi::kFragCoord: return Sem::kFragCoord;
    case Bi::kFrontFacing: return Sem::kFrontFace;
    case Bi::kHelper: return Sem::kHelper;
    case Bi::kInstanceId: return Sem::kInstanceId;
    case Bi::kVertexId: return Sem::kVertexId;
    case Bi::kPointCoord: return Sem::kPointCoord;
    case Bi::kFragColor: case Bi::kFragData: return Sem::kColor;
    case Bi::kFragDepth: return Sem::kDepth;
    case Bi::kSampleId: return Sem::kSampleId;
    case Bi::kSamplePos: return Sem::kSamplePos;
    case Bi::kSampleMask: case Bi::kSampleMaskIn: return Sem::kSampleMask;
    case Bi::kNumGroups: return Sem::kNumGroups;
    case Bi::kGroupId: return Sem::kGroupId;
    case Bi::kLocalId: return Sem::kLocalId;
    case Bi::kGlobalId: return Sem::kGlobalId;
    case Bi::kLocalIndex: return Sem::kLocalIndex;
    case Bi::kPrimitiveIdIn: case Bi::kPrimitiveId: return Sem::kPrimitiveId;
    case Bi::kInvocationId: return Sem::kInvocationId;
    case Bi::kPatchVertices: return Sem::kPatchVertices;
    case Bi::kTessCoord: return Sem::kTessCoord;
    case Bi::kTessOuter: return Sem::kTessOuter;
    case Bi::kTessInner: return Sem::kTessInner;
    case Bi::kLayer: return Sem::kLayer;
    case Bi::kViewport: return Sem::kViewport;
    case Bi::kColor: return Sem::kColor;
    case Bi::kSecondaryColor: idx = 1; return Sem::kColor;
    default: return Sem::kGeneric;
    }
}

void collect_uses(const Shader& sh, Vec<Use>& uses, Vec<uint8_t>& fn_used) {
    uses.clear();
    uses.resize(sh.syms.size());
    fn_used.clear();
    fn_used.resize(sh.fns.size());
    if (sh.flags & kShSpirv) { // compile_spirv() found them in the IR
        for (uint32_t i = 0; i < sh.syms.size(); ++i) uses[i].flags = sh.syms[i].flags;
        return;
    }
    UseWalk w{sh, uses, fn_used};
    for (uint32_t d : sh.inits) w.stmt(d);
    if (sh.main != kNone) {
        fn_used[sh.main] = 1;
        w.stmt(sh.fns[sh.main].body);
    }
}

bool early_tests(const Module& m, bool forced) {
    bool late = false;
    for (const Inst& i : m.code) late |= i.op == Op::kKill;
    for (const Io& o : m.outputs) late |= o.sem == Sem::kDepth || o.sem == Sem::kSampleMask;
    for (const StorageBuf& b : m.sbufs) late |= b.writes;
    for (const Image& i : m.images) late |= i.writes;
    return !late || forced;
}

bool lower_shader(LowerIn& in, Module& m) {
    Lower l(*in.sh, m);
    const bool ok = l.run(in);
    in.scalar_shadow = l.scalar_shadow;
    return ok;
}

bool pure_expr(const Shader& sh, uint32_t id) {
    if (id == kNone) return true;
    const Node& n = sh.nodes[id];
    auto pure = [&](uint32_t c) { return pure_expr(sh, c); };
    switch (n.kind) {
    case NK::kConst: case NK::kVar: return true;
    case NK::kIoBlock: return true;
    case NK::kAssign: case NK::kCall: return false;
    case NK::kUnary: return !is_incdec(n.op) && pure(n.a);
    case NK::kIndex: return pure(n.a) && pure(n.b);
    case NK::kField: case NK::kSwizzle: return pure(n.a);
    case NK::kIntrin: case NK::kCtor:
        if (n.kind == NK::kIntrin && (out_args(static_cast<In>(n.op)) != kNone || is_emit(static_cast<In>(n.op)) || has_effects(static_cast<In>(n.op)) || is_vote(static_cast<In>(n.op))))
            return false;
        for (uint32_t i = 0; i < n.c; ++i)
            if (!pure(list_at(sh, n, i))) return false;
        return true;
    default: return pure(n.a) && pure(n.b) && pure(n.c);
    }
}

bool fold_node(Shader& sh, uint32_t id) {
    const Node n = sh.nodes[id];
    auto is_c = [&](uint32_t c) { return c != kNone && sh.nodes[c].kind == NK::kConst && !sh.nodes[c].type.err(); };
    switch (n.kind) {
    case NK::kUnary:
        if (is_incdec(n.op) || !is_c(n.a)) return false;
        break;
    case NK::kBinary: if (!is_c(n.a) || !is_c(n.b)) return false; break;
    case NK::kIndex: if (!is_c(n.a) || !is_c(n.b)) return false; break;
    case NK::kField: case NK::kSwizzle: if (!is_c(n.a)) return false; break;
    case NK::kCtor: case NK::kIntrin:
        if (n.kind == NK::kIntrin && !intrin_const_foldable(static_cast<In>(n.op))) return false;
        for (uint32_t i = 0; i < n.c; ++i)
            if (!is_c(sh.lists[n.b + i])) return false;
        break;
    default: return false;
    }
    if (has_sampler(sh, n.type)) return false;
    Module m;
    Lower l(sh, m);
    l.vars.resize(sh.syms.size());
    l.bound.resize(sh.syms.size());
    const Val v = l.expr(id);
    Vec<SlotDesc> sl;
    slot_list(sh, n.type, sl);
    Vec<Src> parts; // before the evaluation, as doubles from two registers are moved into one
    for (uint32_t k = 0; l.ok && k < sl.size(); ++k) parts.push(l.src(v, k));
    if (!l.ok || m.failed()) return false;
    Vec<uint32_t> regs;
    if (!regs.resize(static_cast<size_t>(m.temps) * 4)) return false;
    auto fetch = [&](const Src& s, uint32_t out[4], bool wide) { // wide: the signs of doubles are in their second words
        const uint32_t* base = s.file == File::kTemp ? &regs[s.index * 4] : &m.imm[s.index * 4];
        for (uint8_t c = 0; c < 4; ++c) {
            uint32_t x = base[swz_comp(s.swizzle, c)];
            if (s.abs && (!wide || (c & 1))) x &= 0x7fffffffu;
            if (s.neg && (!wide || (c & 1))) x ^= 0x80000000u;
            out[c] = x;
        }
    };
    for (const Inst& in : m.code) {
        const OpInfo& oi = op_info(in.op);
        if (in.dst.file != File::kTemp || in.dst.rel != kNoRel) return false;
        uint32_t s[3][4] = {}, r[4];
        for (uint8_t i = 0; i < oi.srcs; ++i) {
            if ((in.src[i].file != File::kTemp && in.src[i].file != File::kImm) || in.src[i].rel != kNoRel) return false;
            Src sm = in.src[i];
            const bool wide = double_sources(in.op);
            if (wide) sm.swizzle = double_swizzle(sm.swizzle);
            else if (oi.cls != OpClass::kF) sm.neg = sm.abs = false;
            fetch(sm, s[i], wide);
        }
        if (!eval_alu(in, s, r)) return false;
        for (uint8_t c = 0; c < 4; ++c)
            if ((double_result(in.op) ? double_words(in.dst.mask) : in.dst.mask) & (1u << c)) regs[in.dst.index * 4 + c] = r[c];
    }
    Vec<uint32_t> outv;
    for (uint32_t k = 0; k < sl.size(); ++k) {
        Src s = parts[k];
        if (s.file != File::kTemp && s.file != File::kImm) return false;
        if (!n.type.real() && sl[k].base != Base::kFloat && sl[k].base != Base::kDouble) s.neg = s.abs = false;
        uint32_t x[4];
        fetch(s, x, sl[k].base == Base::kDouble);
        for (uint8_t c = 0; c < sl[k].n; ++c) outv.push(x[c]);
    }
    const uint32_t off = static_cast<uint32_t>(sh.consts.size());
    sh.consts.append(outv.data(), outv.size());
    Node& d = sh.nodes[id];
    d.kind = NK::kConst, d.a = off, d.b = d.c = d.d = kNone, d.op = 0;
    return !sh.consts.failed();
}

} // namespace gpu::shader::glsl
