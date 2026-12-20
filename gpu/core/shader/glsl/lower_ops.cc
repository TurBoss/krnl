// GLSL lowering: register/ALU emission, memory, I/O, images, blocks and indexing
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "core/shader/glsl/lower_internal.h"

namespace gpu::shader::glsl {
namespace {

// The operation on doubles in place of one on floats; swap: with the operands exchanged
Op double_op(Op op, bool& swap) {
    swap = op == Op::kSgt || op == Op::kSle;
    switch (op) {
    case Op::kAdd: return Op::kDAdd;
    case Op::kMul: return Op::kDMul;
    case Op::kMad: return Op::kDMad;
    case Op::kDiv: return Op::kDDiv;
    case Op::kRcp: return Op::kDRcp;
    case Op::kSqrt: return Op::kDSqrt;
    case Op::kRsq: return Op::kDRsq;
    case Op::kMin: return Op::kDMin;
    case Op::kMax: return Op::kDMax;
    case Op::kFloor: return Op::kDFloor;
    case Op::kCeil: return Op::kDCeil;
    case Op::kTrunc: return Op::kDTrunc;
    case Op::kRound: return Op::kDRound;
    case Op::kFract: return Op::kDFract;
    case Op::kSign: return Op::kDSign;
    case Op::kSlt: case Op::kSgt: return Op::kDLt;
    case Op::kSge: case Op::kSle: return Op::kDGe;
    case Op::kSeq: return Op::kDEq;
    case Op::kSne: return Op::kDNe;
    default: return op;
    }
}

} // namespace

// Doubles 2k and 2k + 1 of a vector, the last one again beyond its end; those of two registers are gathered in one
Src Lower::src_doubles(Val v, uint32_t k) {
    const uint8_t last = static_cast<uint8_t>(v.t.rows - 1);
    auto at = [&](uint32_t j) { return swz_comp(v.swz, j < last ? static_cast<uint8_t>(j) : last); };
    const uint8_t a = at(2 * k), b = at(2 * k + 1);
    v.swz = swz(a, b, b, b), v.t = mk(Base::kDouble, 2);
    if (a / 2 == b / 2 || (v.file == File::kImm && v.cv == kNone)) return src(words(v, 0, true));
    Val r = tmp(v.t), from = v;
    from.neg = from.abs = false;
    each_words(r, from, [&](const Val& d, const Val& s) { move_words(d, s); });
    r.neg = v.neg, r.abs = v.abs;
    return src(words(r, 0, true));
}

// One register of words of doubles into another
void Lower::move_words(const Val& d, const Val& s) {
    uint8_t mask = 0, sw[4] = {0, 0, 0, 0};
    for (uint8_t j = 0; j < d.t.rows; ++j) mask |= static_cast<uint8_t>(1u << swz_comp(d.swz, j)), sw[swz_comp(d.swz, j)] = swz_comp(s.swz, j);
    Val x = s;
    x.t = mk(Base::kUint, 4), x.swz = swz(sw[0], sw[1], sw[2], sw[3]);
    emit(Op::kMov, dst(d, 0, mask), src(x));
}


// Source operand for slot k of v
Src Lower::src(const Val& v, uint32_t k) {
    if (v.t.dbl() && basic(v.t)) return src_doubles(v, k);
    Src s;
    if (v.file == File::kImm) {
        s.file = File::kImm, s.swizzle = v.swz;
        if (v.cv == kNone) {
            s.index = v.index;
        } else {
            uint32_t off = 0, n = v.t.rows;
            if (!basic(v.t)) {
                Vec<SlotDesc> sl;
                slot_list(sh, v.t, sl);
                if (k < sl.size()) off = sl[k].comp, n = sl[k].n;
                s.swizzle = kSwzId;
            } else {
                off = k * v.t.rows;
            }
            // Swizzle refers to the underlying constant vector, resolve it into the lanes
            uint32_t l[4];
            for (uint32_t i = 0; i < 4; ++i) l[i] = sh.consts[v.cv + off + swz_comp(s.swizzle, i < n ? i : n - 1)];
            s.swizzle = kSwzId;
            s.index = m.imm_u(l[0], l[1], l[2], l[3]);
        }
    } else {
        s.file = v.file, s.swizzle = v.swz, s.buf = v.buf, s.index = v.index + k, s.rel = v.rel,
        s.rel_comp = v.rel_comp;
        if (v.vtx) s.buf = static_cast<uint16_t>(k / v.vtx), s.index = v.index + k % v.vtx;
    }
    s.neg = v.neg, s.abs = v.abs;
    return s;
}

// Move that honours float source modifiers
void Lower::mov(const Dst& d, const Val& v) {
    if (v.neg || v.abs) emit(Op::kMul, d, src(v), src(fimm(1.0f)));
    else emit(Op::kMov, d, src(v));
}


// Removes neg/abs modifiers so the value can feed non-float ops
Val Lower::plain(const Val& v) {
    if (!v.neg && !v.abs) return v;
    Val r = tmp(v.t);
    if (v.t.dbl()) { // the sign is in the second word
        Val x = v;
        x.neg = x.abs = false;
        for (uint32_t k = 0, n = slots(sh, v.t); k < n; ++k) {
            const uint8_t mask = mask_n(v.t.lanes(k % v.t.regs()));
            if (v.abs) emit(v.neg ? Op::kOr : Op::kAnd, dst(r, k, mask), src(x, k), msrc(v.neg ? m.imm_u(0, 1u << 31, 0, 1u << 31) : m.imm_u(~0u, ~0u >> 1, ~0u, ~0u >> 1)));
            else emit(Op::kXor, dst(r, k, mask), src(x, k), msrc(m.imm_u(0, 1u << 31, 0, 1u << 31)));
        }
        return r;
    }
    const uint32_t n = basic(v.t) ? 1 : v.t.cols;
    for (uint32_t k = 0; k < n; ++k) emit(Op::kMul, dst(r, k, mask_n(v.t.rows)), src(v, k), src(fimm(1.0f)));
    return r;
}

// Scalar register usable as a relative index
Val Lower::reg(const Val& v) {
    if (v.file == File::kTemp && !v.neg && !v.abs && v.rel == kNoRel) return v;
    Val r = tmp(mk(v.t.base));
    emit(Op::kMov, dst(r, 0, 1), src(plain(v)));
    return r;
}


// Component-wise op over scalars / vectors / matrix columns with scalar broadcast
Val Lower::alu(Op op, const Type& rt, Val a, Val b, Val c) {
    if (rt.dbl() || a.t.dbl() || b.t.dbl()) return alu_doubles(op, rt, a, b, c);
    const bool fl = op_info(op).cls == OpClass::kF;
    Val* ops[3] = {&a, &b, &c};
    for (Val* o : ops)
        if (o->file != File::kNone && !fl) *o = plain(*o);
    Val r = tmp(rt);
    for (uint32_t k = 0; k < rt.cols; ++k) {
        Src s[3];
        for (int i = 0; i < 3; ++i) {
            if (ops[i]->file == File::kNone) continue;
            const Val o = bcast(*ops[i], rt.rows);
            s[i] = src(o, o.t.cols > 1 ? k : 0);
        }
        emit(op, dst(r, k, mask_n(rt.rows)), s[0], s[1], s[2]);
    }
    return r;
}

// The same on two doubles at a time, for the operations on floats too; float constants widen
Val Lower::alu_doubles(Op op, const Type& rt, Val a, Val b, Val c) {
    bool swap = false;
    op = double_op(op, swap);
    if (swap) {
        const Val x = a;
        a = b, b = x;
    }
    Val* ops[3] = {&a, &b, &c};
    for (Val* o : ops)
        if (double_sources(op) && o->file == File::kImm && o->cv == kNone && o->t.base == Base::kFloat) {
            Val x = dimm(static_cast<double>(u2f(m.imm[o->index * 4])));
            x.neg = o->neg, x.abs = o->abs;
            *o = x;
        }
    const bool wide = rt.dbl();
    Val r = tmp(rt);
    for (uint32_t k = 0; k < rt.cols; ++k)
        for (uint8_t p = 0; p < (rt.rows + 1) / 2; ++p) {
            Src s[3];
            for (int i = 0; i < 3; ++i) {
                if (ops[i]->file == File::kNone) continue;
                Val o = *ops[i];
                if (o.t.matrix()) static_index(o, k);
                o = bcast(o, rt.rows);
                s[i] = o.t.dbl() ? src(o, p) : src(o);
                const uint8_t w = s[i].swizzle;
                if (o.t.dbl()) s[i].swizzle = swz(swz_comp(w, 0) / 2, swz_comp(w, 2) / 2, 0, 0);
                else if (p) s[i].swizzle = swz(swz_comp(w, 2), swz_comp(w, 3), swz_comp(w, 2), swz_comp(w, 3));
            }
            const uint8_t mask = mask_n(rt.rows - 2u * p < 2 ? 1 : 2);
            if (wide || !p) {
                emit(op, dst(r, wide ? k * rt.regs() + p : k, mask), s[0], s[1], s[2]);
            } else { // the results go behind those of the first register
                const Val t = tmp(mk(rt.base, 2));
                emit(op, dst(t, 0, mask), s[0], s[1], s[2]);
                Src x = src(t);
                x.swizzle = swz(0, 1, 0, 1);
                emit(Op::kMov, dst(r, k, static_cast<uint8_t>(mask << 2)), x);
            }
        }
    return r;
}

Val Lower::boolv(Op op, const Val& a, const Val& b) {
    const uint8_t n = a.t.rows > b.t.rows ? a.t.rows : b.t.rows;
    return alu(op, mk(Base::kBool, n), a, b);
}

Val Lower::sel(const Val& c, const Val& a, const Val& b) {
    Val r = tmp(a.t);
    Vec<SlotDesc> sl;
    slot_list(sh, a.t, sl);
    const Val pa = plain(a), pb = plain(b), pc = plain(c);
    for (uint32_t k = 0; k < sl.size(); ++k) {
        Src s = src(bcast(pc, 4), 0);
        if (pc.t.rows > 1 && a.t.dbl()) { // a condition for both words
            const uint8_t x = swz_comp(s.swizzle, static_cast<uint8_t>(2 * k)), y = swz_comp(s.swizzle, static_cast<uint8_t>(2 * k + 1));
            s.swizzle = swz(x, x, y, y);
        }
        const Src x = src(pa, k), y = src(pb, k);
        emit(Op::kSel, dst(r, k, mask_n(sl[k].n)), s, x, y);
    }
    return r;
}

Val Lower::dot(const Val& a, const Val& b) {
    const uint8_t n = a.t.rows;
    if (n == 1) return f2(Op::kMul, a, b);
    if (a.t.dbl()) {
        Val r = f2(Op::kMul, comp(a, 0), comp(b, 0));
        for (uint8_t c = 1; c < n; ++c) r = alu(Op::kMad, r.t, comp(a, c), comp(b, c), r);
        return r;
    }
    const Op op = n == 2 ? Op::kDp2 : n == 3 ? Op::kDp3 : Op::kDp4;
    Val r = tmp(mk(Base::kFloat));
    emit(op, dst(r, 0, 1), src(a), src(b));
    return r;
}

// AND / OR of all components of a bool slot into .x
Val Lower::reduce(Val v, Op op) {
    const uint8_t n = v.t.rows;
    if (n == 1) return v;
    Val r = tmp(mk(Base::kBool));
    v = plain(v);
    emit(op, dst(r, 0, 1), src(comp(v, 0)), src(comp(v, 1)));
    for (uint8_t c = 2; c < n; ++c) emit(op, dst(r, 0, 1), src(r), src(comp(v, c)));
    return r;
}


Val Lower::convert(const Val& v, Base to) {
    const Base from = v.t.base;
    if (from == to) return v;
    const Type rt = v.t.with(to);
    if (to == Base::kDouble) {
        if (from == Base::kBool) return sel(v, with_type(dimm(1.0), rt), with_type(dimm(0.0), rt));
        return alu(from == Base::kFloat ? Op::kF2D : from == Base::kInt ? Op::kI2D : Op::kU2D, rt, v);
    }
    if (from == Base::kDouble)
        return to == Base::kBool ? alu(Op::kDNe, rt, v, dimm(0.0)) : alu(to == Base::kFloat ? Op::kD2F : to == Base::kInt ? Op::kD2I : Op::kD2U, rt, v);
    if (to == Base::kFloat) {
        if (from != Base::kBool) return alu(from == Base::kInt ? Op::kI2F : Op::kU2F, rt, v);
        return alu(Op::kAnd, rt, v, uimm(f2u(1.0f), mk(Base::kInt)));
    }
    if (to != Base::kBool) {
        if (from == Base::kFloat) return alu(to == Base::kInt ? Op::kF2I : Op::kF2U, rt, v);
        if (from != Base::kBool) return with_type(v, rt); // int <-> uint keeps the bit pattern
        return alu(Op::kAnd, rt, v, iimm(1));
    }
    if (from == Base::kFloat) return alu(Op::kSne, rt, v, fimm(0.0f));
    return alu(Op::kINe, rt, v, iimm(0));
}


// Bool data read from the constant buffer is normalized to 0 / ~0
Val Lower::norm(const Val& v) {
    if (v.file != File::kConst || v.t.base != Base::kBool || !basic(v.t)) return v;
    return alu(Op::kINe, v.t, v, iimm(0));
}


void Lower::declare_array(uint32_t idx) {
    size_t lo = 0, hi = alloc_first.size();
    while (lo < hi) {
        const size_t mid = (lo + hi) / 2;
        if (alloc_first[mid] <= idx) lo = mid + 1;
        else hi = mid;
    }
    if (!lo) return;
    const uint32_t f = alloc_first[lo - 1];
    if (idx >= f + alloc_len[lo - 1]) return;
    for (uint32_t d : declared)
        if (d == f) return;
    declared.push(f);
    m.array(f, alloc_len[lo - 1]);
}


// ---- storage buffers and shared memory ----
// Byte address off bytes after location v
Val Lower::mem_addr(const Val& v, uint32_t off) {
    const Type U = mk(Base::kUint);
    if (v.moff == kNone) return uimm(v.boff + off, U);
    const Val r{.t = U, .file = File::kTemp, .swz = swz_rep(0), .index = v.moff};
    return v.boff + off ? alu(Op::kIAdd, U, r, uimm(v.boff + off, U)) : r;
}

Inst& Lower::mem_op(Op buffer, Op shared, const Val& v, const Dst& d, const Src& a, const Src& b, const Src& c) {
    if (v.mem == Val::kBufMem) m.sbuf(static_cast<uint8_t>(v.unit), buffer != Op::kLdG);
    Inst& i = emit(v.mem == Val::kBufMem ? buffer : shared, d, a, b, c);
    i.unit = static_cast<uint8_t>(v.mem == Val::kBufMem ? v.unit : 0);
    return i;
}

void Lower::mem_dyn(Val& v, const Val& i, uint32_t stride) {
    const Type U = mk(Base::kUint);
    Val r = alu(Op::kIMul, U, i, uimm(stride, U));
    if (v.moff != kNone) r = alu(Op::kIAdd, U, r, Val{.t = U, .file = File::kTemp, .swz = swz_rep(0), .index = v.moff});
    v.moff = r.index;
}

void Lower::mem_static_index(Val& v, uint32_t k) {
    const Type t = v.t;
    if (t.arr() && t.base == Base::kStruct && is_block(t)) v.unit += k * t.elem().count();
    else if (t.arr()) v.boff += k * std140_stride(sh, t, v.rowm, v.tight);
    else if (t.matrix() && !v.rowm) v.boff += k * std140_matrix(t, false, v.tight);
    else if (t.matrix()) v.boff += k * (t.dbl() ? 8 : 4), v.step = static_cast<uint8_t>(std140_matrix(t, true, v.tight)), v.rowm = false;
    else return void(v = comp(v, static_cast<uint8_t>(k)));
    v.t = t.arr() ? t.elem() : t.col();
}

void Lower::mem_dyn_index(Val& v, const Val& i) {
    const Type t = v.t;
    if (t.arr()) {
        mem_dyn(v, i, std140_stride(sh, t, v.rowm, v.tight)), v.t = t.elem();
    } else if (t.matrix()) {
        mem_dyn(v, i, !v.rowm ? std140_matrix(t, false, v.tight) : t.dbl() ? 8 : 4);
        if (v.rowm) v.step = static_cast<uint8_t>(std140_matrix(t, true, v.tight)), v.rowm = false;
        v.t = t.col();
    } else { // the component the swizzle puts there
        Val c = i;
        if (v.swz != kSwzId) {
            c = iimm(swz_comp(v.swz, 0));
            for (uint8_t k = 1; k < t.rows; ++k) c = sel(alu(Op::kIEq, mk(Base::kBool), i, iimm(k)), iimm(swz_comp(v.swz, k)), c);
        }
        mem_dyn(v, c, v.comp_bytes());
        v.swz = swz_rep(0), v.t = mk(t.base);
    }
}

Val Lower::mem_load(const Val& v) {
    if (v.t.dbl()) {
        const Val r = tmp(v.t);
        each_words(r, v, [&](const Val& d, const Val& s) { move_words(d, mem_load(s)); });
        return r;
    }
    uint8_t need = 0;
    for (uint8_t k = 0; k < v.t.rows; ++k) need |= static_cast<uint8_t>(1u << swz_comp(v.swz, k));
    Val r = tmp(mk(v.t.base, 4));
    if (v.step == 4) {
        const Src a = src(mem_addr(v, 0));
        mem_op(Op::kLdG, Op::kLdS, v, dst(r, 0, need), a);
    } else {
        for (uint8_t c = 0; c < 4; ++c) { // the IR adds 4 * c
            if (!(need >> c & 1)) continue;
            const Src a = src(mem_addr(v, c * (v.step - 4u)));
            mem_op(Op::kLdG, Op::kLdS, v, dst(r, 0, static_cast<uint8_t>(1u << c)), a);
        }
    }
    r.swz = v.swz, r.t = v.t, r.fresh = false;
    return v.t.base == Base::kBool ? alu(Op::kINe, v.t, r, iimm(0)) : r;
}

void Lower::mem_store(const Val& d, Val s) {
    if (d.t.dbl()) return each_words(d, bcast(plain(s), d.t.rows), [&](const Val& a, const Val& b) { mem_store(a, b); });
    s = bcast(plain(norm(s)), d.t.rows);
    if (d.t.base == Base::kBool) s = alu(Op::kAnd, d.t, s, iimm(1));
    uint8_t mask = 0, sw[4] = {0, 0, 0, 0};
    for (uint8_t j = 0; j < d.t.rows; ++j) {
        const uint8_t ph = swz_comp(d.swz, j);
        mask |= static_cast<uint8_t>(1u << ph), sw[ph] = swz_comp(s.swz, j);
    }
    s.swz = swz(sw[0], sw[1], sw[2], sw[3]);
    if (s.file == File::kImm) s.t = mk(s.t.base, 4);
    const Src data = src(s);
    for (uint8_t c = 0; c < 4; ++c) {
        Dst to;
        to.mask = d.step == 4 ? mask : static_cast<uint8_t>(mask & 1u << c);
        if (!to.mask) continue;
        const Src a = src(mem_addr(d, d.step == 4 ? 0 : c * (d.step - 4u)));
        mem_op(Op::kStG, Op::kStS, d, to, a, data);
        if (d.step == 4) break;
    }
}

// Copies aggregates of which at least one is in memory
void Lower::mem_copy(const Val& d, const Val& s) {
    const Type& t = d.t;
    if (basic(t)) return store(d, load(s));
    const uint32_t n = t.arr() ? static_cast<uint32_t>(t.length()) : t.matrix() ? t.cols : sh.structs[t.strct].count;
    for (uint32_t k = 0; k < n; ++k) {
        Val a = d, b = s;
        if (t.arr() || t.matrix()) static_index(a, k), static_index(b, k);
        else field_off(a, k), field_off(b, k);
        mem_copy(a, b);
    }
}

// Elements of a runtime-sized array, from the bytes bound
Val Lower::buffer_length(const Val& v) {
    const Type U = mk(Base::kUint);
    if (v.mem != Val::kBufMem) return iimm(v.t.length());
    if (v.bdyn != kNone) {
        const Val r = tmp(mk(Base::kInt));
        emit(Op::kMov, dst(r, 0, 1), src(iimm(0)));
        each_block(v, [&](const Val& e) { emit(Op::kMov, dst(r, 0, 1), src(buffer_length(e))); });
        return r;
    }
    const Val size{.t = U, .file = File::kConst, .swz = swz_rep(static_cast<uint8_t>(v.unit & 3)), .index = sbuf_size + v.unit / 4};
    const Val n = alu(Op::kUDiv, U, alu(Op::kISub, U, size, uimm(v.boff, U)), uimm(std140_stride(sh, v.t, v.rowm, v.tight), U));
    return with_type(sel(alu(Op::kUGe, mk(Base::kBool), size, uimm(v.boff, U)), n, uimm(0, U)), mk(Base::kInt));
}

// Operation op of the order of In::kAtomicAdd to kAtomicCompSwap; the comparand comes before the new value
AtomOp Lower::atom_op(uint32_t op, Base b) {
    constexpr AtomOp kOps[] = {AtomOp::kAdd, AtomOp::kIMin, AtomOp::kIMax, AtomOp::kAnd, AtomOp::kOr, AtomOp::kXor, AtomOp::kXchg, AtomOp::kCmpXchg};
    if (b == Base::kUint && op == 1) return AtomOp::kUMin;
    if (b == Base::kUint && op == 2) return AtomOp::kUMax;
    return kOps[op];
}

Val Lower::mem_atomic(uint32_t op, const Val& v, const Val& x, const Val& y) {
    if (v.bdyn != kNone) {
        const Val r = tmp(mk(x.t.base));
        emit(Op::kMov, dst(r, 0, 1), src(iimm(0)));
        each_block(v, [&](const Val& e) { emit(Op::kMov, dst(r, 0, 1), src(mem_atomic(op, e, x, y))); });
        return r;
    }
    const AtomOp ao = atom_op(op, x.t.base);
    const bool cas = ao == AtomOp::kCmpXchg;
    const Val r = tmp(mk(x.t.base));
    const uint8_t c = swz_comp(v.swz, 0);
    const Src a = src(mem_addr(v, c * v.step)), d = src(bcast(plain(cas ? y : x), 4)), cmp = cas ? src(bcast(plain(x), 4)) : d;
    mem_op(Op::kAtomG, Op::kAtomS, v, dst(r, 0, 1), a, d, cmp).atom = ao;
    return r;
}

Val Lower::counter(In in, const Val* a) {
    const Type U = mk(Base::kUint);
    if (a[0].mem == Val::kNoMem) return fail("atomic counter not bound"), uimm(0, U);
    if (in == In::kCounterRead) return mem_load(with_type(a[0], U));
    if (in == In::kCounterInc) return mem_atomic(0, a[0], uimm(1, U), {});
    if (in == In::kCounterDec) return alu(Op::kISub, U, mem_atomic(0, a[0], uimm(~0u, U), {}), uimm(1, U));
    if (in == In::kCounterSub) return mem_atomic(0, a[0], alu(Op::kINeg, U, a[1]), {});
    return mem_atomic(static_cast<uint32_t>(in) - static_cast<uint32_t>(In::kCounterAdd), a[0], a[1], a[2]);
}


// ---- inputs and outputs of tessellation shaders ----
void Lower::io_dyn_index(Val& v, const Val& i, uint32_t stride, uint32_t len) {
    const Type I = mk(Base::kInt);
    Val r = alu(Op::kIMul, I, i, iimm(static_cast<int32_t>(stride)));
    if (v.moff == kNone) {
        v.dfirst = v.index, v.dlen = len * stride, v.dstep = stride;
    } else {
        r = alu(Op::kIAdd, I, r, Val{.t = I, .file = File::kTemp, .swz = swz_rep(0), .index = v.moff});
        for (uint32_t a = stride; a;) { // the greatest common divisor
            const uint32_t b = v.dstep % a;
            v.dstep = a, a = b;
        }
    }
    v.moff = r.index;
}

// Slot k of v without pending index
Val Lower::io_slot(const Val& v, uint32_t k) {
    const IoSlot& s = iomap[v.index + (v.vtx ? k % v.vtx : k)];
    if (s.reg == kNone) return fimm(0.0f);
    auto at = [&](uint32_t c) { return static_cast<uint8_t>(s.comp + (swz_comp(v.swz, static_cast<uint8_t>(c)) < s.n ? swz_comp(v.swz, static_cast<uint8_t>(c)) : s.n - 1)); };
    Val r{.t = mk(v.t.dbl() ? Base::kUint : v.t.base, 4), .file = v.file, .swz = swz(at(0), at(1), at(2), at(3)), .index = s.reg};
    if (v.vtx) r.buf = static_cast<uint16_t>(k / v.vtx);
    else r.buf = v.buf, r.rel = v.rel, r.rel_comp = v.rel_comp;
    return r;
}

Val Lower::io_load(const Val& v) {
    if (v.moff == kNone && v.dyn == kNone && basic(v.t) && !v.t.dbl() && v.file == File::kInput) return with_type(io_slot(v, 0), v.t);
    Val from = v, r = v;
    from.moff = from.dyn = kNone;
    r.mem = Val::kNoMem, r.file = File::kTemp, r.buf = 0, r.rel = kNoRel, r.vtx = 0, r.moff = kNone;
    if (v.moff != kNone) { // all elements the index may select
        from.index = v.dfirst, from.swz = kSwzId;
        const uint32_t a = m.temp(v.dlen);
        for (uint32_t k = 0; k < v.dlen; ++k) emit(Op::kMov, rdst(a + k), src(io_slot(from, k)));
        m.array(a, v.dlen);
        r.index = a + (v.index - v.dfirst), r.rel = v.moff, r.rel_comp = 0;
        return load(r);
    }
    if (basic(v.t)) {
        from.swz = kSwzId;
        uint32_t n = 1; // registers of the vector the components are from
        for (uint8_t j = 0; j < (v.dyn != kNone ? v.dyn_n : v.t.rows) && v.t.dbl(); ++j) n = swz_comp(v.swz, j) > 1 ? 2 : n;
        r.index = m.temp(n);
        for (uint32_t k = 0; k < n; ++k) emit(Op::kMov, rdst(r.index + k), src(io_slot(from, k)));
        return load(r);
    }
    r = tmp(v.t);
    Vec<SlotDesc> sl;
    slot_list(sh, v.t, sl);
    for (uint32_t k = 0; k < sl.size(); ++k) emit(Op::kMov, dst(r, k, mask_n(sl[k].n)), src(io_slot(from, k)));
    return r;
}

// Other invocations see every store, so components of no concern are not written
void Lower::io_store(const Val& d, Val s) {
    if (!basic(d.t)) {
        s = load(s);
        if (s.file != File::kTemp || s.neg || s.abs) s = materialize(s);
        Vec<SlotDesc> sl;
        slot_list(sh, d.t, sl);
        for (uint32_t k = 0; k < sl.size(); ++k) {
            Val a = d, b = s;
            a.index += k, b.index += k, a.t = b.t = mk(sl[k].base == Base::kDouble ? Base::kUint : sl[k].base, sl[k].n);
            io_store(a, b);
        }
        return;
    }
    if (d.t.dbl()) {
        s = bcast(plain(load(s)), d.dyn == kNone ? d.t.rows : 4);
        if (d.dyn == kNone) return each_words(d, s, [&](const Val& a, const Val& b) { io_store(a, b); });
        for (uint8_t c = 0; c < d.dyn_n; ++c) {
            const Val is = alu(Op::kIEq, mk(Base::kBool), Val{.t = mk(Base::kInt), .file = File::kTemp, .swz = swz_rep(0), .index = d.dyn}, iimm(c));
            Val e = d;
            e.dyn = kNone;
            emit(Op::kIf, {}, src(bcast(is, 4)));
            io_store(words(e, c, false), words(s, 0, false));
            emit(Op::kEndIf, {});
        }
        return;
    }
    s = bcast(plain(load(s)), 4);
    auto put = [&](uint32_t at, uint8_t swizzle, uint8_t n) {
        const IoSlot& o = iomap[at];
        if (o.reg == kNone) return;
        uint8_t mask = 0, sw[4] = {0, 0, 0, 0};
        for (uint8_t j = 0; j < n; ++j) {
            const uint8_t c = static_cast<uint8_t>(o.comp + swz_comp(swizzle, j));
            mask |= static_cast<uint8_t>(1u << c), sw[c] = swz_comp(s.swz, j);
        }
        Val x = s;
        x.swz = swz(sw[0], sw[1], sw[2], sw[3]);
        if (x.file == File::kImm) x.t = mk(x.t.base, 4);
        emit(Op::kMov, odst(o.reg, mask), src(x));
    };
    auto when = [&](uint32_t r, uint32_t is) {
        const Val c = alu(Op::kIEq, mk(Base::kBool), Val{.t = mk(Base::kInt), .file = File::kTemp, .swz = swz_rep(0), .index = r}, iimm(static_cast<int32_t>(is)));
        emit(Op::kIf, {}, src(bcast(c, 4)));
    };
    auto vec = [&](uint32_t at) {
        if (d.dyn == kNone) return put(at, d.swz, d.t.rows);
        for (uint8_t c = 0; c < d.dyn_n; ++c) when(d.dyn, c), put(at, swz_rep(swz_comp(d.swz, c)), 1), emit(Op::kEndIf, {});
    };
    if (d.moff == kNone) return vec(d.index);
    for (uint32_t k = 0; d.index + k < d.dfirst + d.dlen; k += d.dstep) when(d.moff, k), vec(d.index + k), emit(Op::kEndIf, {});
}

Val Lower::image_unit(In in, const Type& rt, const Val* a, uint32_t unit) {
    const Val& iv = a[0];
    const TexTarget tt = image_target(iv.t.samp);
    const bool ms = ms_image(iv);
    if (in == In::kImageSize) return Val{.t = rt, .file = File::kConst, .index = image_size + unit};
    if (in == In::kImageSamples) return Val{.t = rt, .file = File::kConst, .swz = swz_rep(3), .index = image_size + unit};
    m.image(static_cast<uint8_t>(unit), tt, samp_ret(iv.t.ret), in != In::kImageLoad);
    const Src at = src(plain(a[1]));
    Inst* i;
    Val r;
    if (in == In::kImageLoad) {
        r = tmp(rt);
        i = &emit(Op::kLdImg, dst(r, 0, kMaskAll), at);
    } else if (in == In::kImageStore) {
        const Src data = src(plain(a[ms ? 3 : 2]));
        Dst all;
        all.mask = kMaskAll;
        i = &emit(Op::kStImg, all, at, data);
    } else {
        const Val &x = a[ms ? 3 : 2], &y = a[ms ? 4 : 3];
        const AtomOp ao = atom_op(static_cast<uint32_t>(in) - static_cast<uint32_t>(In::kImageAdd), rt.base);
        const bool cas = ao == AtomOp::kCmpXchg;
        r = tmp(rt);
        const Src d = src(bcast(plain(cas ? y : x), 4)), cmp = cas ? src(bcast(plain(x), 4)) : d;
        i = &emit(Op::kAtomImg, dst(r, 0, 1), at, d, cmp);
        i->atom = ao;
    }
    i->unit = static_cast<uint8_t>(unit), i->target = tt;
    return r;
}

Val Lower::image(In in, const Type& rt, const Val* a) {
    if (a[0].samp == kNone) return fail("image not bound"), a[0];
    if (a[0].samp_dyn == kNone) return image_unit(in, rt, a, a[0].samp);
    // Dynamically indexed array: only the unit the index names is accessed
    const Val idx{.t = mk(Base::kInt), .file = File::kTemp, .swz = swz_rep(a[0].samp_dyn_comp), .index = a[0].samp_dyn};
    const bool value = in != In::kImageStore;
    const Val r = value ? tmp(rt) : Val{};
    if (value) emit(Op::kMov, dst(r, 0, mask_n(rt.rows)), src(iimm(0)));
    for (uint32_t k = 0; k < a[0].samp_n; k += a[0].samp_step) {
        emit(Op::kIf, {}, src(bcast(alu(Op::kIEq, mk(Base::kBool), idx, iimm(static_cast<int32_t>(k))), 4)));
        const Val x = image_unit(in, rt, a, a[0].samp + k);
        if (value) emit(Op::kMov, dst(r, 0, mask_n(rt.rows)), src(x));
        emit(Op::kEndIf, {});
    }
    return r;
}

void Lower::block_index(Val& v, const Val& i) {
    const Type e = v.t.elem(), I = mk(Base::kInt);
    Val r = e.arr() ? alu(Op::kIMul, I, i, iimm(static_cast<int32_t>(e.count()))) : i;
    if (v.bdyn == kNone) v.bn = v.t.count();
    else r = alu(Op::kIAdd, I, r, Val{.t = I, .file = File::kTemp, .swz = swz_rep(0), .index = v.bdyn});
    const Val o = tmp(I);
    emit(Op::kMov, dst(o, 0, 1), src(r));
    v.bdyn = o.index, v.t = e;
}


// Copies all slots of src into the location dst (same type)
void Lower::copy(const Val& d, const Val& s) {
    if (s.t.dbl() && (s.neg || s.abs)) return copy(d, plain(s));
    if (s.bdyn != kNone) return copy(d, load(s));
    if (d.bdyn != kNone) return each_block(d, [&](const Val& e) { copy(e, s); });
    if (d.mem == Val::kIoMem) return io_store(d, s);
    if (s.mem == Val::kIoMem) return copy(d, io_load(s));
    if (d.mem || s.mem) return mem_copy(d, s);
    if (basic(d.t)) {
        store(d, s);
        return;
    }
    Vec<SlotDesc> sl;
    slot_list(sh, d.t, sl);
    for (uint32_t k = 0; k < sl.size(); ++k) {
        const uint8_t mk_ = mask_n(sl[k].n);
        if (s.file == File::kConst && sl[k].base == Base::kBool) emit(Op::kINe, dst(d, k, mk_), src(s, k), src(iimm(0)));
        else if (s.neg || s.abs) emit(Op::kMul, dst(d, k, mk_), src(s, k), src(fimm(1.0f)));
        else emit(Op::kMov, dst(d, k, mk_), src(s, k));
    }
}


// Stores a scalar / vector / aggregate value through a location
void Lower::store(const Val& d, Val s) {
    if (d.bdyn != kNone) {
        s = load(s);
        return each_block(d, [&](const Val& e) { store(e, s); });
    }
    if (!basic(d.t)) {
        copy(d, s);
        return;
    }
    if (d.mem == Val::kIoMem) return io_store(d, s);
    if (d.mem) return mem_store(d, s);
    s = norm(s);
    if (d.dyn != kNone) {
        const Val ps = plain(s);
        for (uint8_t c = 0; c < d.dyn_n; ++c) {
            const uint8_t ph = swz_comp(d.swz, c);
            Val e = tmp(mk(Base::kBool));
            emit(Op::kIEq, dst(e, 0, 1), src(Val{.t = mk(Base::kInt), .file = File::kTemp, .swz = swz_rep(0), .index = d.dyn}),
                 src(iimm(c)));
            Val cur = d;
            cur.dyn = kNone, cur.swz = swz_rep(ph);
            if (d.t.dbl()) {
                const Val w = words(cur, 0, false), x = words(bcast(comp(ps, 0), 4), 0, true);
                const Src was = src(cur);
                emit(Op::kSel, dst(w, 0, static_cast<uint8_t>(3u << 2 * (ph & 1))), src(bcast(e, 4)), src(x), was);
                continue;
            }
            emit(Op::kSel, dst(d, 0, static_cast<uint8_t>(1u << ph)), src(bcast(e, 4)), src(bcast(comp(ps, 0), 4)), src(cur));
        }
        return;
    }
    const uint8_t n = d.t.rows;
    s = bcast(s, n);
    if (d.t.dbl()) {
        s = plain(s);
        if (n > 1 && overlaps(d, s)) s = gathered(s);
        return each_words(d, s, [&](const Val& a, const Val& b) { move_words(a, b); });
    }
    uint8_t mask = 0, sw[4] = {0, 0, 0, 0};
    for (uint8_t j = 0; j < n; ++j) {
        const uint8_t ph = swz_comp(d.swz, j);
        mask |= static_cast<uint8_t>(1u << ph);
        sw[ph] = swz_comp(s.swz, j);
    }
    Val ss = s;
    ss.swz = swz(sw[0], sw[1], sw[2], sw[3]);
    // The swizzle now addresses destination lanes beyond the value's own width
    if (ss.file == File::kImm) ss.t = mk(ss.t.base, 4);
    if (s.neg || s.abs) emit(Op::kMul, dst(d, 0, mask), src(ss), src(fimm(1.0f)));
    else emit(Op::kMov, dst(d, 0, mask), src(ss));
}

Val Lower::gathered(const Val& s) {
    const Val r = tmp(s.t);
    each_words(r, s, [&](const Val& a, const Val& b) { move_words(a, b); });
    return r;
}

// Stores a scalar in a component of a vector or matrix of registers
void Lower::put(Val d, uint8_t col, uint8_t row, const Val& s) {
    if (d.t.matrix()) static_index(d, col);
    store(comp(d, row), s);
}


// Reads a location as a value
Val Lower::load(Val v) {
    if (v.bdyn != kNone) {
        const Val r = tmp(v.t);
        Vec<SlotDesc> sl;
        slot_list(sh, v.t, sl);
        for (uint32_t k = 0; k < sl.size(); ++k) emit(Op::kMov, dst(r, k, mask_n(sl[k].n)), src(iimm(0)));
        each_block(v, [&](const Val& e) { copy(r, load(e)); });
        return r;
    }
    if (v.mem == Val::kIoMem) return io_load(v);
    if (v.mem) {
        if (basic(v.t)) return mem_load(v);
        const Val r = tmp(v.t);
        mem_copy(r, v);
        return r;
    }
    if (v.blk) {
        Val r = tmp(v.t);
        block_copy(r, v);
        return r;
    }
    if (v.dyn != kNone) {
        Val r = tmp(mk(v.t.base));
        Val base = v;
        base.dyn = kNone;
        const Val di{.t = mk(Base::kInt), .file = File::kTemp, .swz = swz_rep(0), .index = v.dyn};
        Val c0 = base;
        c0.swz = swz_rep(swz_comp(v.swz, 0));
        const uint8_t mask = mask_n(r.t.words());
        emit(Op::kMov, dst(r, 0, mask), src(c0));
        for (uint8_t c = 1; c < v.dyn_n; ++c) {
            Val e = tmp(mk(Base::kBool));
            emit(Op::kIEq, dst(e, 0, 1), src(di), src(iimm(c)));
            Val cc = base;
            cc.swz = swz_rep(swz_comp(v.swz, c));
            emit(Op::kSel, dst(r, 0, mask), src(bcast(e, mask == 1 ? 1 : 4)), src(cc), src(r));
        }
        return norm(with_type(r, v.t));
    }
    return norm(v);
}


// A constant array as constant buffer data, laid out like a uniform with that initializer; unchanged when the
// buffer is full
Val Lower::const_array(const Val& v) {
    const uint32_t n = slots(sh, v.t);
    for (const ConstArr& c : const_arrs)
        if (c.cv == v.cv && c.slots == n) return Val{.t = v.t, .file = File::kConst, .index = c.slot};
    if (!const_data) return v;
    const uint32_t at = cbuf_vec4s + static_cast<uint32_t>(const_data->size() / 4);
    if (at + n > max_vec4s) return v;
    Vec<SlotDesc> sl;
    slot_list(sh, v.t, sl);
    const size_t base = const_data->size();
    if (!const_data->resize(base + size_t{n} * 4) || !const_arrs.push(ConstArr{v.cv, n, at})) {
        fail("out of memory");
        return v;
    }
    for (uint32_t k = 0; k < n; ++k)
        for (uint8_t c = 0; c < 4; ++c) (*const_data)[base + k * 4 + c] = k < sl.size() && c < sl[k].n ? sh.consts[v.cv + sl[k].comp + c] : 0;
    return Val{.t = v.t, .file = File::kConst, .index = at};
}

Val Lower::materialize(const Val& v) {
    Val r = tmp(v.t);
    copy(r, v);
    return r;
}

Val Lower::var(uint32_t sym) {
    if (!bound[sym]) {
        const Symbol& s = sh.syms[sym];
        Val v;
        v.t = eff_type(sym);
        if (s.qual == Qual::kShared) { // behind each other in declaration order of use
            const Std140 l = std140(sh, v.t, false, true);
            v.mem = Val::kSharedMem, v.tight = true, v.boff = (m.shared_bytes + l.align - 1) & ~(l.align - 1);
            m.shared_bytes = v.boff + ((l.size + 3) & ~3u);
        } else if (s.qual == Qual::kBuffer || v.t.base == Base::kAtomic) {
            if (!links || links[sym].sbuf == kNone) {
                fail("storage buffer not allocated");
                return v;
            }
            v.mem = Val::kBufMem, v.unit = links[sym].sbuf, v.tight = true, v.boff = s.offset;
            if (s.block != kNone) {
                const Block& b = sh.blocks[s.block];
                const Struct& st = sh.structs[b.strct];
                v.tight = b.tight();
                if (s.memb != kNone) v.rowm = sh.members[st.first + s.memb].row_major, v.boff = std140_offset(sh, st, s.memb, false, v.tight);
            }
        } else if (s.block != kNone) {
            if (!links || !links[sym].cbuf) {
                fail("uniform block not allocated");
                return v;
            }
            const Struct& st = sh.structs[sh.blocks[s.block].strct];
            const uint32_t n = sh.blocks[s.block].arr.count();
            for (uint32_t k = 0; k < n; ++k)
                m.cbuf(static_cast<uint16_t>(links[sym].cbuf + k), std140_offset(sh, st, st.count, false) / 16);
            v.file = File::kConst, v.buf = links[sym].cbuf, v.blk = true;
            if (s.memb != kNone) v.rowm = sh.members[st.first + s.memb].row_major, v.boff = std140_offset(sh, st, s.memb, false);
            v = block_slots(v);
        } else if (s.qual == Qual::kUniform) {
            if (!links || (links[sym].slot == kNone && links[sym].samp == kNone)) {
                fail("uniform not allocated");
                return v;
            }
            v.file = links[sym].slot == kNone ? File::kNone : File::kConst;
            v.index = links[sym].slot == kNone ? 0 : links[sym].slot;
            v.samp = links[sym].samp;
            if (const uint8_t c = v.t.dbl() ? links[sym].comp / 2 : links[sym].comp) { // packed: components c .. c + rows - 1
                const uint8_t l = static_cast<uint8_t>(c + v.t.rows - 1);
                auto at = [&](uint8_t k) { return static_cast<uint8_t>(c + k < l ? c + k : l); };
                v.swz = swz(at(0), at(1), at(2), at(3));
            }
        } else {
            v = tmp(v.t);
        }
        bind(sym, v);
    }
    Val v = vars[sym];
    v.fresh = false;
    return v;
}


// ---- uniform blocks ----
// Vectors, matrices stored by columns and arrays of these have one vector per vec4: plain constant operands
Val Lower::block_slots(Val v) {
    if (!v.blk || v.t.base == Base::kStruct || (v.rowm && v.t.cols > 1)) return v;
    v.blk = v.rowm = false, v.index = v.boff / 16;
    if (const uint8_t c = v.t.dbl() ? v.boff / 8 % 2 : v.boff / 4 % 4) {
        const uint8_t l = static_cast<uint8_t>(c + v.t.rows - 1);
        auto at = [&](uint32_t k) { return static_cast<uint8_t>(c + k < l ? c + k : l); };
        v.swz = swz(at(0), at(1), at(2), at(3));
    }
    return v;
}

void Lower::block_copy(const Val& d, const Val& s) {
    if (!s.blk) {
        copy(d, s);
    } else if (s.t.arr() || s.t.base == Base::kStruct) {
        const uint32_t n = s.t.arr() ? static_cast<uint32_t>(s.t.length()) : sh.structs[s.t.strct].count;
        for (uint32_t k = 0; k < n; ++k) {
            Val a = d, b = s;
            if (s.t.arr()) static_index(a, k), static_index(b, k);
            else field_off(a, k), field_off(b, k);
            block_copy(a, b);
        }
    } else {
        for (uint8_t r = 0; r < s.t.rows; ++r)
            for (uint8_t c = 0; c < s.t.cols; ++c)
                if (s.t.dbl()) put(d, c, r, comp(block_row(s, r), c));
                else emit(Op::kMov, dst(d, c, static_cast<uint8_t>(1u << r)), src(comp(block_row(s, r), c)));
    }
}


// ---- references ----
// GL_ARB_shading_language_packing: n components of `bits` bits, component 0 in the low bits
Val Lower::pack_norm(const Val& in, uint8_t n, uint32_t bits, bool snorm) {
    const Type F = mk(Base::kFloat), U = mk(Base::kUint);
    const Val v = plain(in);
    const float scale = static_cast<float>((1u << (snorm ? bits - 1u : bits)) - 1u);
    Val r{};
    for (uint8_t k = 0; k < n; ++k) {
        Val c = alu(Op::kMin, F, alu(Op::kMax, F, comp(v, k), fimm(snorm ? -1.0f : 0.0f)), fimm(1.0f));
        c = alu(Op::kRound, F, alu(Op::kMul, F, c, fimm(scale)));
        Val u = snorm ? with_type(alu(Op::kF2I, mk(Base::kInt), c), U) : alu(Op::kF2U, U, c);
        if (snorm) u = alu(Op::kAnd, U, u, uimm((1u << bits) - 1u, U));
        if (k) u = alu(Op::kShl, U, u, uimm(k * bits, U));
        r = k ? alu(Op::kOr, U, r, u) : u;
    }
    return r;
}

Val Lower::unpack_norm(const Val& in, uint8_t n, uint32_t bits, bool snorm) {
    const Type F = mk(Base::kFloat), U = mk(Base::kUint), I = mk(Base::kInt);
    const Val p = plain(in);
    const float scale = static_cast<float>((1u << (snorm ? bits - 1u : bits)) - 1u);
    Val r = tmp(mk(Base::kFloat, n));
    for (uint8_t k = 0; k < n; ++k) {
        Val f;
        if (snorm) { // sign extension: the field to the top, then an arithmetic shift down
            Val s = alu(Op::kShl, U, p, uimm(32u - (k + 1u) * bits, U));
            f = alu(Op::kI2F, F, alu(Op::kIShr, I, with_type(s, I), uimm(32u - bits, U)));
        } else {
            f = alu(Op::kU2F, F, alu(Op::kAnd, U, alu(Op::kUShr, U, p, uimm(k * bits, U)), uimm((1u << bits) - 1u, U)));
        }
        f = alu(Op::kDiv, F, f, fimm(scale));
        if (snorm) f = alu(Op::kMax, F, f, fimm(-1.0f)); // -2^(bits-1) maps below -1
        emit(Op::kMov, dst(r, 0, static_cast<uint8_t>(1u << k)), src(bcast(f, 4)));
    }
    return r;
}

// Half-float bits of f, rounded to nearest even; NaN stays NaN, overflow becomes infinity
Val Lower::half_bits(const Val& f) {
    const Type F = mk(Base::kFloat), U = mk(Base::kUint), B = mk(Base::kBool);
    auto u = [&](uint32_t x) { return uimm(x, U); };
    const Val bits = with_type(f.neg || f.abs ? alu(Op::kMov, F, f) : f, U);
    const Val sign = alu(Op::kAnd, U, alu(Op::kUShr, U, bits, u(16)), u(0x8000));
    const Val ab = alu(Op::kAnd, U, bits, u(0x7fffffff));
    const Val odd = alu(Op::kAnd, U, alu(Op::kUShr, U, ab, u(13)), u(1));
    const Val norm = alu(Op::kUShr, U, alu(Op::kIAdd, U, alu(Op::kIAdd, U, ab, u(0xc8000fffu)), odd), u(13)); // - (112 << 23) + 0xfff
    // below 2^-14: adding 0.5 leaves the rounded subnormal half in the low mantissa bits
    const Val sub = alu(Op::kISub, U, with_type(alu(Op::kAdd, F, with_type(ab, F), fimm(0.5f)), U), u(0x3f000000));
    Val h = sel(alu(Op::kULt, B, ab, u(0x38800000)), sub, norm);
    h = sel(alu(Op::kUGe, B, ab, u(0x477ff000)), u(0x7c00), h); // 65520 and up round to infinity
    h = sel(alu(Op::kUGe, B, ab, u(0x7f800001)), u(0x7e00), h);
    return alu(Op::kOr, U, h, sign);
}

// Float of the half in bits [shift, shift + 16) of p
Val Lower::half_float(const Val& p, uint32_t shift) {
    const Type F = mk(Base::kFloat), U = mk(Base::kUint), B = mk(Base::kBool);
    auto u = [&](uint32_t x) { return uimm(x, U); };
    const Val h = shift ? alu(Op::kUShr, U, p, u(shift)) : p;
    const Val mag = alu(Op::kShl, U, alu(Op::kAnd, U, h, u(0x7fff)), u(13));
    const Val e = alu(Op::kAnd, U, mag, u(0x0f800000));
    const Val norm = alu(Op::kIAdd, U, mag, u(0x38000000)); // exponent bias 15 to 127
    const Val inf = alu(Op::kIAdd, U, norm, u(0x38000000));
    // subnormal: 2^-14 * (1 + m) - 2^-14
    const Val den = with_type(alu(Op::kAdd, F, with_type(alu(Op::kIAdd, U, norm, u(0x00800000)), F), fimm(-0x1p-14f)), U);
    Val o = sel(alu(Op::kIEq, B, e, u(0)), den, norm);
    o = sel(alu(Op::kIEq, B, e, u(0x0f800000)), inf, o);
    o = alu(Op::kOr, U, o, alu(Op::kShl, U, alu(Op::kAnd, U, h, u(0x8000)), u(16)));
    return with_type(o, F);
}


// Determinant of the square sub-matrix of m over the columns and rows in the masks, expanded along its
// first column
Val Lower::minor_det(const Val& m, uint8_t cols, uint8_t rows) {
    const uint8_t c0 = static_cast<uint8_t>(__builtin_ctz(cols)), rest = static_cast<uint8_t>(cols & (cols - 1u));
    Val col = m;
    static_index(col, c0);
    if (!rest) return comp(col, static_cast<uint8_t>(__builtin_ctz(rows)));
    Val acc{};
    bool first = true, odd = false;
    for (uint8_t r = 0; r < 4; ++r) {
        if (!(rows >> r & 1u)) continue;
        const Val sub = minor_det(m, rest, static_cast<uint8_t>(rows & ~(1u << r)));
        const Val e = odd ? neg(comp(col, r)) : comp(col, r);
        acc = first ? alu(Op::kMul, mk(m.t.base), e, sub) : alu(Op::kMad, mk(m.t.base), e, sub, acc);
        first = false, odd = !odd;
    }
    return acc;
}


void Lower::static_index(Val& v, uint32_t k) {
    if (v.bdyn != kNone && v.t.arr() && v.t.base == Base::kStruct && is_block(v.t)) return block_index(v, iimm(static_cast<int32_t>(k)));
    if (v.bdyn != kNone && v.blk && v.t.matrix()) v = load(v);
    const Type t = v.t;
    if (v.reg_mem()) return mem_static_index(v, k);
    if (v.vtx) {
        v.buf = static_cast<uint16_t>(k), v.vtx = 0, v.t = t.elem();
        return;
    }
    if (v.blk) {
        if (t.arr() && t.base == Base::kStruct && is_block(t)) v.buf = static_cast<uint16_t>(v.buf + k * t.elem().count());
        else if (t.arr()) v.boff += k * std140_stride(sh, t, v.rowm);
        v.t = t.elem();
        if (!t.arr()) { // column of a matrix stored by rows
            Val r = tmp(t.col());
            for (uint8_t i = 0; i < t.rows; ++i)
                if (t.dbl()) put(r, 0, i, comp(block_row(v, i), static_cast<uint8_t>(k)));
                else emit(Op::kMov, dst(r, 0, static_cast<uint8_t>(1u << i)), src(comp(block_row(v, i), static_cast<uint8_t>(k))));
            v = r;
        }
        v = block_slots(v);
        return;
    }
    if (t.arr()) {
        const Type e = t.elem();
        v.index += k * slots(sh, e);
        if (v.samp != kNone) v.samp += k * samplers(sh, e);
        if (v.cv != kNone) v.cv += k * comps(sh, e);
        v.t = e;
    } else if (t.matrix()) {
        v.index += k * t.regs();
        if (v.cv != kNone) v.cv += k * t.words();
        v.t = t.col();
    } else {
        v = comp(v, static_cast<uint8_t>(k));
    }
}

void Lower::dyn_index(Val& v, Val i) {
    if ((v.blk || v.reg_mem()) && v.t.arr() && v.t.base == Base::kStruct && is_block(v.t)) return block_index(v, i);
    if (v.bdyn != kNone && v.blk && v.t.matrix()) v = load(v);
    const Type t = v.t;
    if (v.reg_mem()) return mem_dyn_index(v, i);
    i = reg(i);
    if (v.vtx) {
        v.rel = i.index, v.rel_comp = swz_comp(i.swz, 0), v.vtx = 0, v.t = t.elem();
        return;
    }
    if (!t.arr() && !t.matrix()) {
        if (swz_comp(i.swz, 0)) {
            Val r = tmp(mk(Base::kInt));
            emit(Op::kMov, dst(r, 0, 1), src(i));
            i = r;
        }
        if (v.neg || v.abs) v = materialize(v);
        v.dyn = i.index;
        v.dyn_n = t.rows;
        v.t = mk(t.base);
        return;
    }
    if (v.blk) {
        block_dyn_index(v, i);
        return;
    }
    const Type e = t.arr() ? t.elem() : t.col();
    if (v.mem) {
        io_dyn_index(v, i, slots(sh, e), t.arr() ? static_cast<uint32_t>(t.length()) : t.cols);
        v.t = e;
        return;
    }
    if (t.arr() && v.samp != kNone && t.length() > 0 && samplers(sh, e)) {
        // The texture call selects among the array's units by the unit offset from samp
        const uint32_t step = samplers(sh, e);
        samp_offset(v, step == 1 ? i : alu(Op::kIMul, mk(Base::kInt), i, iimm(static_cast<int32_t>(step))));
        v.samp_n = (v.samp_n ? v.samp_n : 1) + static_cast<uint32_t>(t.length() - 1) * step;
        v.samp_step = divisor(v.samp_step, step);
        if (t.base != Base::kStruct || !slots(sh, e)) return void(v.t = e);
    }
    if (v.file == File::kImm && v.cv != kNone && t.arr() && !v.neg && !v.abs) v = const_array(v);
    if (v.file == File::kImm || v.file == File::kInput || v.file == File::kOutput || v.neg || v.abs)
        v = materialize(v);
    if (v.file == File::kTemp) declare_array(v.index);
    add_rel(v, i, slots(sh, e));
    v.t = e;
}

void Lower::samp_offset(Val& v, const Val& off) {
    Val r = off;
    if (v.samp_dyn != kNone) r = alu(Op::kIAdd, mk(Base::kInt), r, Val{.t = mk(Base::kInt), .file = File::kTemp, .swz = swz_rep(v.samp_dyn_comp), .index = v.samp_dyn});
    r = reg(r);
    v.samp_dyn = r.index, v.samp_dyn_comp = swz_comp(r.swz, 0);
}

// Adds i * stride vec4s to the relative index
void Lower::add_rel(Val& v, const Val& i, uint32_t stride) {
    Val r = i;
    if (stride != 1) r = alu(Op::kIMul, mk(Base::kInt), i, iimm(static_cast<int32_t>(stride)));
    if (v.rel != kNoRel) {
        Val prev{.t = mk(Base::kInt), .file = File::kTemp, .swz = swz_rep(v.rel_comp), .index = v.rel};
        r = alu(Op::kIAdd, mk(Base::kInt), r, prev);
    }
    v.rel = r.index, v.rel_comp = swz_comp(r.swz, 0);
}

void Lower::block_dyn_index(Val& v, const Val& i) {
    const Type t = v.t;
    if (t.arr()) {
        add_rel(v, i, std140_stride(sh, t, v.rowm) / 16);
        v.t = t.elem();
        v = block_slots(v);
        return;
    }
    Val r = tmp(t.col());
    for (uint8_t k = 0; k < t.rows; ++k) {
        Val row = block_row(v, k);
        dyn_index(row, i);
        if (t.dbl()) put(r, 0, k, load(row));
        else emit(Op::kMov, dst(r, 0, static_cast<uint8_t>(1u << k)), src(comp(load(row), 0)));
    }
    v = r;
}

void Lower::field_off(Val& v, uint32_t mi) {
    const Struct& st = sh.structs[v.t.strct];
    if (v.reg_mem()) {
        v.boff += std140_offset(sh, st, mi, v.rowm, v.tight);
        v.t = sh.members[st.first + mi].type, v.rowm |= sh.members[st.first + mi].row_major;
        return;
    }
    if (v.blk) {
        v.boff += std140_offset(sh, st, mi, v.rowm);
        v.t = sh.members[st.first + mi].type, v.rowm |= sh.members[st.first + mi].row_major;
        v = block_slots(v);
        return;
    }
    for (uint32_t i = 0; i < mi; ++i) {
        const Type& mt = sh.members[st.first + i].type;
        v.index += slots(sh, mt);
        if (v.samp != kNone) v.samp += samplers(sh, mt);
        if (v.cv != kNone) v.cv += comps(sh, mt);
    }
    v.t = sh.members[st.first + mi].type;
}

// Out and inout arguments are lvalues evaluated once, before the call (GLSL 1.20 section 6.1.1):
// dynamic indices are copied so the callee changing the index variable does not move the copy-out.
Val Lower::pinned(Val v) {
    auto copy_index = [&](uint32_t reg, uint8_t c) {
        const Val r = tmp(mk(Base::kInt));
        emit(Op::kMov, dst(r, 0, 1), src(Val{.t = mk(Base::kInt), .file = File::kTemp, .swz = swz_rep(c), .index = reg}));
        return r.index;
    };
    if (v.rel != kNoRel) v.rel = copy_index(v.rel, v.rel_comp), v.rel_comp = 0;
    if (v.dyn != kNone) v.dyn = copy_index(v.dyn, 0);
    return v;
}

Val Lower::ref(uint32_t id) {
    const Node n = sh.nodes[id];
    switch (n.kind) {
    case NK::kVar: return var(n.a);
    case NK::kIndex: {
        Val b = ref(n.a);
        const Node& in = sh.nodes[n.b];
        if (in.kind == NK::kConst) static_index(b, sh.consts[in.a]);
        else dyn_index(b, expr(n.b));
        b.fresh = false;
        return b;
    }
    case NK::kField: {
        Val b = ref(n.a);
        field_off(b, n.b);
        b.fresh = false;
        return b;
    }
    case NK::kSwizzle: {
        Val b = ref(n.a);
        uint8_t c[4];
        for (uint8_t i = 0; i < 4; ++i) c[i] = swz_comp(b.swz, swz_comp(static_cast<uint8_t>(n.b), i));
        b.swz = swz(c[0], c[1], c[2], c[3]);
        b.t = n.type;
        return b;
    }
    default: return expr(id);
    }
}

} // namespace gpu::shader::glsl
