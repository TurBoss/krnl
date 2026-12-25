// NV40-format vertex program compiler (Tegra 2/3, NV4x, RSX): value analysis and instruction selection from the krnl shader IR
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/nv-common/vp/lir.h"
#include "core/shader/webs.h"

// Values, their kinds and virtual registers come from the shared webs analysis (core/shader/webs.h)
namespace fb::nv::vp {
namespace {

namespace ir = gpu::shader;
using gpu::Vec;
using lir::File;
using lir::Inst;
using lir::Kind;
using lir::kNone;
using lir::Opnd;
using ir::webs::Front;
using ir::webs::ir_reads;
using ir::webs::Kd;
using ir::webs::kB;
using ir::webs::kI;
using ir::webs::kUses;
using ir::webs::sign_test;

uint32_t fbits(float v) {
    uint32_t u;
    __builtin_memcpy(&u, &v, 4);
    return u;
}
float bitsf(uint32_t u) {
    float v;
    __builtin_memcpy(&v, &u, 4);
    return v;
}

bool finite(uint32_t bits) { return (bits & 0x7f800000u) != 0x7f800000u; }
uint8_t rep(uint8_t c) { return ir::swz_rep(c); }

// Constant slots
struct Slots {
    uint32_t max = 0; // the target's constant slots
    Vec<Const> list;
    Vec<uint8_t> imm_used; // per slot: components holding immediates (kImmediate slots only)
    struct Block {
        uint16_t buf;
        uint32_t base, n; // slot base is the zero below buffer vec4 0
    };
    Vec<Block> blocks;
    uint32_t instance = kNone;

    const Block* block(uint16_t buf) const {
        for (const Block& b : blocks)
            if (b.buf == buf) return &b;
        return nullptr;
    }
    uint32_t add(const Const& c, uint8_t imm_mask) {
        if (list.size() >= max) return kNone;
        list.push(c);
        imm_used.push(imm_mask);
        return static_cast<uint32_t>(list.size() - 1);
    }
    // Slot of vec4 `index` of `buf` whose components in to_float hold integers. A relatively read buffer is a block of
    // raw slots, integer reads of it get slots of their own.
    uint32_t uniform(uint16_t buf, uint32_t index, uint8_t to_float) {
        if (const Block* b = block(buf); b && !to_float) return b->base + 1 + index;
        for (uint32_t s = 0; s < list.size(); ++s) {
            const Const& c = list[s];
            if (c.kind == ConstKind::kUniform && c.buf == buf && c.index == index && c.to_float == to_float &&
                !(block(buf) && s > block(buf)->base && s <= block(buf)->base + block(buf)->n))
                return s;
        }
        Const c;
        c.kind = ConstKind::kUniform, c.buf = buf, c.index = index, c.to_float = to_float;
        return add(c, 0);
    }
    // Slot holding the values; comp[v] receives the component of vals[v]
    uint32_t imm(const uint32_t* vals, uint32_t n, uint8_t* comp) {
        for (uint32_t s = 0; s < list.size(); ++s) {
            if (list[s].kind != ConstKind::kImmediate) continue;
            uint8_t usedm = imm_used[s];
            uint32_t v = 0;
            for (; v < n; ++v) {
                uint32_t c = 0;
                while (c < 4 && !((usedm >> c & 1) && list[s].value[c] == vals[v])) ++c;
                if (c == 4) {
                    c = 0;
                    while (c < 4 && (usedm >> c & 1)) ++c;
                    if (c == 4) break;
                    usedm |= static_cast<uint8_t>(1u << c);
                }
                comp[v] = static_cast<uint8_t>(c);
            }
            if (v < n) continue;
            for (v = 0; v < n; ++v) list[s].value[comp[v]] = vals[v];
            imm_used[s] = usedm;
            return s;
        }
        Const c;
        for (uint32_t v = 0; v < n; ++v) c.value[v] = vals[v], comp[v] = static_cast<uint8_t>(v);
        return add(c, static_cast<uint8_t>((1u << n) - 1));
    }
};

struct Isel {
    const ir::Module& m;
    Front& a;
    lir::Code& code;
    Program& out;
    const Target& t;
    Slots slots;
    Vec<uint8_t> exp_of;    // IR output -> export register
    Vec<uint8_t> unsat;     // per export: written without saturation
    Vec<uint8_t> sat_fold;  // per IR instruction: 1 skipped, 2 a saturating move of the skipped one's source
    const char* why = nullptr;
    uint32_t end_label = 0;
    bool end_used = false;
    // A0.x holds the clamped value of register a0_reg component a0_comp for constant index a0_index
    bool a0_valid = false;
    uint32_t a0_reg = 0, a0_comp = 0, a0_index = 0, a0_buf = 0;
    bool rel_copy = false; // the instruction reads constants at several relative addresses

    Isel(const ir::Module& mod, Front& f, lir::Code& c, Program& p, const Target& tg) : m(mod), a(f), code(c), out(p), t(tg) {
        slots.max = t.consts;
    }

    bool fail(const char* w) {
        if (!why) why = w;
        return false;
    }
    uint32_t reg() { return code.regs++; }
    uint32_t label() { return code.labels++; }

    Opnd regop(uint32_t r, uint8_t swz = isa::kSwzId) {
        Opnd o;
        o.file = File::kReg, o.index = r, o.swz = swz;
        return o;
    }
    Opnd immop(float x) {
        Opnd o;
        o.file = File::kImm;
        for (uint32_t& v : o.imm) v = fbits(x);
        return o;
    }
    void push(const Inst& x) {
        if (x.kind == Kind::kLabel || x.kind == Kind::kBra) a0_valid = false;
        if (x.exp != isa::kNoExport && !x.sat) unsat[x.exp] = 1;
        if (a0_valid && lir::writes_reg(x) && x.dst == a0_reg) a0_valid = false;
        code.insts.push(x);
    }
    Opnd materialize(const Opnd& o, uint8_t positions);
    void legalize(Inst& x);
    void put(Inst x) {
        if (x.sat && !t.saturate) return put_clamped(x);
        legalize(x);
        push(x);
    }
    // Without saturation: the result into a fresh register, then max(x, 0) and min(x, 1) with its destination
    void put_clamped(Inst x) {
        const uint32_t r = reg();
        Inst fin = vec(isa::kVMin, x.dst, x.mask, regop(r), immop(1.0f));
        fin.exp = x.exp, fin.pred = x.pred, fin.partial = x.partial, fin.cond = x.cond, fin.cc_swz = x.cc_swz;
        x.sat = false, x.dst = r, x.exp = isa::kNoExport, x.pred = false, x.partial = false;
        legalize(x);
        push(x);
        put(vec(isa::kVMax, r, x.mask, regop(r), immop(0.0f)));
        const bool was = fin.exp != isa::kNoExport && unsat[fin.exp];
        legalize(fin);
        push(fin);
        if (fin.exp != isa::kNoExport) unsat[fin.exp] = was; // clamped all the same
    }
    Inst vec(uint8_t op, uint32_t dst, uint8_t mask, const Opnd& s0 = {}, const Opnd& s1 = {}, const Opnd& s2 = {}) {
        Inst x;
        x.kind = Kind::kVec, x.op = op, x.dst = dst, x.mask = mask;
        x.s[0] = s0, x.s[1] = s1, x.s[2] = s2;
        return x;
    }
    Inst sca(uint8_t op, uint32_t dst, uint8_t mask, const Opnd& c) {
        Inst x;
        x.kind = Kind::kSca, x.op = op, x.dst = dst, x.mask = mask;
        x.s[2] = c;
        return x;
    }
    void branch(uint32_t lbl, uint8_t cond = isa::kTr, uint8_t cc_swz = isa::kSwzId) {
        Inst x;
        x.kind = Kind::kBra, x.op = isa::kSBra, x.label = lbl, x.cond = cond, x.cc_swz = cc_swz;
        push(x);
    }
    void place(uint32_t lbl) {
        Inst x;
        x.kind = Kind::kLabel, x.label = lbl;
        push(x);
    }

    Opnd src(uint32_t i, uint32_t k, bool fmods);
    Opnd rel_const(const ir::Src& s, uint32_t i, uint32_t k, uint32_t slot, uint8_t rd);
    Opnd rel_temp(const ir::Src& s, uint32_t i, uint32_t k);
    bool cond_branch(uint32_t i, uint8_t cond, uint32_t lbl);
    void find_clamps();
    bool inst(uint32_t i, uint32_t& next);
    bool run();
};

Opnd Isel::materialize(const Opnd& o, uint8_t positions) {
    Inst mv = vec(isa::kVMov, reg(), positions, o);
    const uint32_t r = mv.dst;
    legalize(mv);
    push(mv);
    return regop(r);
}

void Isel::legalize(Inst& x) {
    // Immediates: one slot for all of them unless the instruction also reads another constant
    uint32_t vals[12], nv = 0;
    bool other_const = false, too_many = false;
    for (uint32_t k = 0; k < 3; ++k) {
        const Opnd& o = x.s[k];
        if (o.file == File::kConst) other_const = true;
        if (o.file != File::kImm) continue;
        const uint8_t nd = lir::need(x, k);
        for (uint32_t p = 0; p < 4; ++p) {
            if (!(nd >> p & 1)) continue;
            uint32_t v = 0;
            while (v < nv && vals[v] != o.imm[p]) ++v;
            if (v == nv) vals[nv++] = o.imm[p];
        }
    }
    if (nv > 4) too_many = true;
    for (uint32_t k = 0; k < 3; ++k) {
        Opnd& o = x.s[k];
        if (o.file != File::kImm) continue;
        const uint8_t nd = lir::need(x, k);
        uint32_t lv[4], ln = 0;
        const uint32_t* set = vals;
        uint32_t n = nv;
        if (other_const || too_many) {
            for (uint32_t p = 0; p < 4; ++p) {
                if (!(nd >> p & 1)) continue;
                uint32_t v = 0;
                while (v < ln && lv[v] != o.imm[p]) ++v;
                if (v == ln) lv[ln++] = o.imm[p];
            }
            set = lv, n = ln;
        }
        uint8_t comp[12] = {};
        const uint32_t s = slots.imm(set, n, comp);
        if (s == kNone) {
            fail("out of vertex shader constants");
            return;
        }
        uint8_t swz = 0;
        for (uint32_t p = 0; p < 4; ++p) {
            uint32_t v = 0;
            if (nd >> p & 1)
                while (v < n && set[v] != o.imm[p]) ++v;
            swz |= static_cast<uint8_t>((v < n ? comp[v] : 0) << (2 * p));
        }
        Opnd c;
        c.file = File::kConst, c.index = s, c.swz = swz;
        if (other_const || too_many) o = materialize(c, nd);
        else o = c;
    }
    // One constant slot and one attribute per instruction
    int ck = -1, ak = -1;
    for (uint32_t k = 0; k < 3; ++k) {
        Opnd& o = x.s[k];
        if (o.file == File::kConst) {
            if (ck < 0) ck = static_cast<int>(k);
            else if (x.s[ck].index != o.index || x.s[ck].rel != o.rel) {
                Opnd plain = o;
                plain.neg = plain.abs = false;
                Opnd r = materialize(plain, lir::need(x, k));
                r.swz = isa::kSwzId, r.neg = o.neg, r.abs = o.abs;
                o = r;
            }
        } else if (o.file == File::kAttr) {
            if (ak < 0) ak = static_cast<int>(k);
            else if (x.s[ak].index != o.index) {
                Opnd plain = o;
                plain.neg = plain.abs = false;
                Opnd r = materialize(plain, lir::need(x, k));
                r.neg = o.neg, r.abs = o.abs;
                o = r;
            }
        }
    }
}

// Relative constant read: A0.x = the index clamped to one past each end of the buffer, whose zero slots answer it
Opnd Isel::rel_const(const ir::Src& s, uint32_t i, uint32_t k, uint32_t slot, uint8_t rd) {
    const uint32_t r = a.vreg(a.u(i, k, 4));
    const Slots::Block* b = slots.block(s.buf);
    if (!a0_valid || a0_reg != r || a0_comp != s.rel_comp || a0_index != s.index || a0_buf != s.buf) {
        const uint32_t t = reg();
        put(vec(isa::kVMax, t, 1, regop(r, rep(s.rel_comp)), immop(-static_cast<float>(s.index) - 1.0f)));
        put(vec(isa::kVMin, t, 1, regop(t), immop(static_cast<float>(b->n - s.index))));
        Inst arl = vec(isa::kVArl, kNone, 1, regop(t));
        push(arl);
        a0_valid = true, a0_reg = r, a0_comp = s.rel_comp, a0_index = s.index, a0_buf = s.buf;
    }
    Opnd o;
    o.file = File::kConst, o.index = slot, o.rel = true, o.swz = s.swizzle;
    if (!rel_copy) return o;
    return materialize(o, rd);
}

// Relative temp read: the element is selected by condition code tests, out of range reads 0
Opnd Isel::rel_temp(const ir::Src& s, uint32_t i, uint32_t k) {
    const ir::TempArray* arr = nullptr;
    for (const ir::TempArray& t : m.arrays)
        if (s.index >= t.first && s.index < t.first + t.len) arr = &t;
    const uint32_t r = a.vreg(a.u(i, k, 4)), d = reg();
    put(vec(isa::kVMov, d, 0xf, immop(0.0f)));
    for (uint32_t j = 0; j < arr->len; ++j) {
        Inst t = vec(isa::kVAdd, kNone, 0xf, regop(r, rep(s.rel_comp)), {},
                     immop(static_cast<float>(static_cast<int32_t>(s.index - arr->first) - static_cast<int32_t>(j))));
        t.cc_set = true;
        put(t);
        Inst mv = vec(isa::kVMov, d, 0xf, regop(a.vreg((arr->first + j) * 4), s.swizzle));
        mv.pred = mv.partial = true, mv.cond = isa::kEq;
        put(mv);
    }
    return regop(d);
}

// Operand for source k of IR instruction i, in the representation of its kind
Opnd Isel::src(uint32_t i, uint32_t k, bool fmods) {
    const ir::Inst& in = m.code[i];
    const ir::Src& s = in.src[k];
    Opnd o;
    const uint8_t rd = ir_reads(in, k);
    switch (s.file) {
    case ir::File::kTemp:
        if (s.rel != ir::kNoRel) {
            o = rel_temp(s, i, k);
            break;
        }
        for (uint32_t p = 0; p < 4; ++p)
            if (rd >> p & 1) o = regop(a.vreg(a.u(i, k, p)), s.swizzle);
        break;
    case ir::File::kInput: {
        const ir::Io& io = m.inputs[s.index];
        if (io.sem == ir::Sem::kInstanceId) {
            if (slots.instance == kNone) {
                Const c;
                c.kind = ConstKind::kInstanceId;
                slots.instance = slots.add(c, 0);
            }
            o.file = File::kConst, o.index = slots.instance, o.swz = s.swizzle;
            if (slots.instance == kNone) fail("out of vertex shader constants");
        } else {
            o.file = File::kAttr, o.index = io.index, o.swz = s.swizzle;
            out.attribs |= static_cast<uint16_t>(1u << io.index);
            for (uint32_t p = 0; p < 4; ++p)
                if ((rd >> p & 1) && a.kd(a.u(i, k, p)) == kI) out.int_attribs |= static_cast<uint16_t>(1u << io.index);
        }
        break;
    }
    case ir::File::kConst: {
        uint8_t to_float = 0;
        for (uint32_t p = 0; p < 4; ++p) {
            if (!(rd >> p & 1)) continue;
            const uint8_t c = ir::swz_comp(s.swizzle, static_cast<uint8_t>(p));
            const Kd kd = a.kd(a.u(i, k, p));
            if (kd == kB) fail("boolean constant read without a comparison");
            if (kd == kI) to_float |= static_cast<uint8_t>(1u << c);
        }
        if (s.rel != ir::kNoRel && to_float) fail("relative integer constant read");
        const uint32_t slot = slots.uniform(s.buf, s.index, to_float);
        if (slot == kNone) {
            fail("out of vertex shader constants");
            break;
        }
        o.file = File::kConst, o.index = slot, o.swz = s.swizzle;
        if (s.rel != ir::kNoRel) o = rel_const(s, i, k, slot, rd);
        break;
    }
    case ir::File::kImm:
        o.file = File::kImm;
        for (uint32_t p = 0; p < 4; ++p) {
            if (!(rd >> p & 1)) continue;
            const uint32_t bits = m.imm[s.index * 4 + ir::swz_comp(s.swizzle, static_cast<uint8_t>(p))];
            uint32_t v = bits;
            switch (a.kd(a.u(i, k, p))) {
            case kI: v = fbits(static_cast<float>(static_cast<int32_t>(bits))); break;
            case kB:
                if (bits && bits != 0xffffffffu) fail("boolean immediate other than 0 and ~0");
                v = bits ? fbits(1.0f) : 0;
                break;
            default:
                if (fmods) {
                    if (s.abs) v &= 0x7fffffffu;
                    if (s.neg) v ^= 0x80000000u;
                }
                break;
            }
            o.imm[p] = v;
        }
        return o;
    default:
        fail("unsupported source file");
        return o;
    }
    if (fmods) o.neg = s.neg, o.abs = s.abs;
    return o;
}

// Branch to lbl when the condition test of source 0's x holds
bool Isel::cond_branch(uint32_t i, uint8_t cond, uint32_t lbl) {
    Opnd c = src(i, 0, false);
    Inst t = vec(isa::kVMov, kNone, 1, c);
    t.cc_set = true;
    put(t);
    branch(lbl, cond, rep(0));
    return !why;
}

struct Ctl {
    ir::Op op;
    uint32_t a, b; // If: else label, end label; Loop: head, exit
    bool has_else;
};

// min(max(x, 0), 1) and max(min(x, 1), 0) of a value nothing else reads: a saturated move
void Isel::find_clamps() {
    auto imm_all = [&](const ir::Src& s, float v, uint8_t mask) {
        if (s.file != ir::File::kImm || s.neg || s.abs) return false;
        for (uint32_t p = 0; p < 4; ++p)
            if ((mask >> p & 1) && m.imm[s.index * 4 + ir::swz_comp(s.swizzle, static_cast<uint8_t>(p))] != fbits(v)) return false;
        return true;
    };
    for (uint32_t i = 1; i < m.code.size(); ++i) {
        const ir::Inst& in = m.code[i];
        const ir::Inst& pv = m.code[i - 1];
        const bool lo_hi = pv.op == ir::Op::kMax && in.op == ir::Op::kMin, hi_lo = pv.op == ir::Op::kMin && in.op == ir::Op::kMax;
        if (!(lo_hi || hi_lo) || sat_fold[i - 1] || pv.dst.file != ir::File::kTemp || pv.dst.rel != ir::kNoRel || pv.dst.sat)
            continue;
        const float pv_k = lo_hi ? 0.0f : 1.0f, in_k = lo_hi ? 1.0f : 0.0f;
        const int pk = imm_all(pv.src[1], pv_k, pv.dst.mask) ? 0 : imm_all(pv.src[0], pv_k, pv.dst.mask) ? 1 : -1;
        const int ik = imm_all(in.src[1], in_k, in.dst.mask) ? 0 : imm_all(in.src[0], in_k, in.dst.mask) ? 1 : -1;
        if (pk < 0 || ik < 0) continue;
        const ir::Src& ps = pv.src[pk];
        const ir::Src& is = in.src[ik];
        if (ps.file == ir::File::kImm || ps.rel != ir::kNoRel || is.file != ir::File::kTemp || is.rel != ir::kNoRel || is.neg ||
            is.abs || is.index != pv.dst.index)
            continue;
        bool ok = true;
        for (uint32_t p = 0; p < 4 && ok; ++p) {
            if (!(in.dst.mask >> p & 1)) continue;
            const uint32_t x = a.u(i, static_cast<uint32_t>(ik), p);
            const uint32_t c = ir::swz_comp(is.swizzle, static_cast<uint8_t>(p));
            ok = x == a.def[i - 1] + c && (pv.dst.mask >> c & 1);
        }
        for (uint32_t c = 0; c < 4 && ok; ++c)
            if (pv.dst.mask >> c & 1) ok = a.reads[a.def[i - 1] + c] <= 1;
        if (!ok) continue;
        sat_fold[i - 1] = 1, sat_fold[i] = 2;
    }
}

bool Isel::run() {
    if (!sat_fold.resize(m.code.size()) || !unsat.resize(t.exports)) return fail("out of memory");
    find_clamps();
    end_label = label();
    code.regs = a.vregs;
    // Zero for the values a use may see before any write: the interpreter starts with zeroed temps
    Vec<uint8_t> zero;
    if (!zero.resize(a.vregs)) return fail("out of memory");
    for (uint32_t x = 0; x < a.nt * 4; ++x)
        if (a.used[x] || a.pinned[x / 4]) zero[a.vreg(x)] |= static_cast<uint8_t>(1u << (x & 3));
    for (uint32_t r = 0; r < a.vregs; ++r)
        if (zero[r]) put(vec(isa::kVMov, r, zero[r], immop(0.0f)));
    // Relatively read constant buffers lie in one block of slots, framed by zeros
    for (uint32_t i = 0; i < m.code.size(); ++i)
        for (uint32_t k = 0; k < ir::op_info(m.code[i].op).srcs; ++k) {
            const ir::Src& s = m.code[i].src[k];
            if (s.file != ir::File::kConst || s.rel == ir::kNoRel || slots.block(s.buf)) continue;
            uint32_t n = 0;
            for (const ir::ConstBuf& cb : m.cbufs)
                if (cb.binding == s.buf) n = cb.vec4s;
            if (slots.list.size() + n + 2 > t.consts) return fail("relatively addressed constants beyond the constant memory");
            Slots::Block b{s.buf, static_cast<uint32_t>(slots.list.size()), n};
            slots.blocks.push(b);
            for (uint32_t v = 0; v < n + 2; ++v) {
                Const c;
                c.kind = v == 0 || v == n + 1 ? ConstKind::kImmediate : ConstKind::kUniform;
                c.buf = s.buf, c.index = v - 1;
                slots.add(c, c.kind == ConstKind::kImmediate ? 0xf : 0);
            }
        }
    Vec<Ctl> ctl;
    for (uint32_t i = 0; i < m.code.size() && !why;) {
        const ir::Inst& in = m.code[i];
        uint32_t next = i + 1;
        switch (in.op) {
        case ir::Op::kIf: {
            // if (c) break / continue / return, and their else forms, branch at once
            auto target = [&](uint32_t j, uint32_t& lbl) {
                if (j >= m.code.size()) return false;
                const ir::Op o = m.code[j].op;
                if (o == ir::Op::kRet) return end_used = true, lbl = end_label, true;
                if (o != ir::Op::kBreak && o != ir::Op::kCont) return false;
                for (uint32_t l = static_cast<uint32_t>(ctl.size()); l; --l)
                    if (ctl[l - 1].op == ir::Op::kLoop) return lbl = o == ir::Op::kBreak ? ctl[l - 1].b : ctl[l - 1].a, true;
                return false;
            };
            uint32_t lbl = 0;
            if (i + 2 < m.code.size() && m.code[i + 2].op == ir::Op::kEndIf && target(i + 1, lbl)) {
                cond_branch(i, isa::kNe, lbl);
                next = i + 3;
                break;
            }
            if (i + 3 < m.code.size() && m.code[i + 1].op == ir::Op::kElse && m.code[i + 3].op == ir::Op::kEndIf &&
                target(i + 2, lbl)) {
                cond_branch(i, isa::kEq, lbl);
                next = i + 4;
                break;
            }
            Ctl c{in.op, label(), label(), false};
            cond_branch(i, isa::kEq, c.a);
            ctl.push(c);
            break;
        }
        case ir::Op::kElse:
            branch(ctl.back().b);
            place(ctl.back().a);
            ctl.back().has_else = true;
            break;
        case ir::Op::kEndIf:
            place(ctl.back().has_else ? ctl.back().b : ctl.back().a);
            ctl.pop();
            break;
        case ir::Op::kLoop: {
            Ctl c{in.op, label(), label(), false};
            place(c.a);
            ctl.push(c);
            break;
        }
        case ir::Op::kEndLoop:
            branch(ctl.back().a);
            place(ctl.back().b);
            ctl.pop();
            break;
        case ir::Op::kBreak: case ir::Op::kCont:
            for (uint32_t l = static_cast<uint32_t>(ctl.size()); l; --l)
                if (ctl[l - 1].op == ir::Op::kLoop) {
                    branch(in.op == ir::Op::kBreak ? ctl[l - 1].b : ctl[l - 1].a);
                    break;
                }
            break;
        case ir::Op::kRet:
            end_used = true;
            branch(end_label);
            break;
        default:
            inst(i, next);
            break;
        }
        i = next;
        if (code.insts.failed() || slots.list.failed()) return fail("out of memory");
    }
    if (!why) place(end_label);
    return !why;
}

bool Isel::inst(uint32_t i, uint32_t& next) {
    (void)next;
    const ir::Inst& in = m.code[i];
    const ir::OpInfo& info = ir::op_info(in.op);
    if (in.op == ir::Op::kNop || sat_fold[i] == 1) return true;
    const bool fmods = info.cls == ir::OpClass::kF || info.cls == ir::OpClass::kAny;
    const uint8_t mask = in.dst.mask;
    if (in.dst.sat && info.cls == ir::OpClass::kI) return fail("saturated integer result");
    if (info.cls != ir::OpClass::kF && info.cls != ir::OpClass::kI && info.cls != ir::OpClass::kAny)
        return fail("texture, memory, double and other operations the vertex processor does not have");
    // Destination: the IR temp's register, a fresh one for a relative write, or the export
    const bool to_temp = in.dst.file == ir::File::kTemp && in.dst.rel == ir::kNoRel;
    uint32_t dreg = to_temp ? a.vreg(a.def[i] + static_cast<uint32_t>(__builtin_ctz(mask))) : kNone;
    uint8_t exp = isa::kNoExport;
    if (in.dst.file == ir::File::kOutput) exp = exp_of[in.dst.index];
    if (in.dst.rel != ir::kNoRel) dreg = reg();
    const uint32_t final_reg = dreg;
    // Sequences whose later steps read a source in the destination register, and predicated results for an
    // export, go through a fresh register
    auto reads_dst = [&]() {
        if (dreg == kNone) return false;
        for (uint32_t k = 0; k < info.srcs; ++k)
            if (in.src[k].file == ir::File::kTemp && in.src[k].rel == ir::kNoRel)
                for (uint32_t p = 0; p < 4; ++p)
                    if (a.u(i, k, p) != kNone && a.vreg(a.u(i, k, p)) == dreg) return true;
        return false;
    };
    bool via = false;
    auto finish = [&](Inst x) { // the instruction producing the IR result
        x.sat = in.dst.sat;
        if (!via) x.exp = exp;
        put(x);
    };
    auto out_reg = [&](bool predicated, bool steps) {
        if ((predicated && exp != isa::kNoExport) || (steps && reads_dst())) {
            via = true;
            return reg();
        }
        return dreg;
    };
    auto S = [&](uint32_t k) { return src(i, k, fmods); };
    {
        int first = -1;
        rel_copy = false;
        for (uint32_t k = 0; k < info.srcs; ++k) {
            const ir::Src& s = in.src[k];
            if (s.file != ir::File::kConst || s.rel == ir::kNoRel) continue;
            if (first < 0) {
                first = static_cast<int>(k);
                continue;
            }
            const ir::Src& f = in.src[first];
            if (f.index != s.index || f.buf != s.buf || f.rel_comp != s.rel_comp ||
                a.vreg(a.u(i, static_cast<uint32_t>(first), 4)) != a.vreg(a.u(i, k, 4)))
                rel_copy = true;
        }
    }
    auto kd_dst = [&](uint32_t c) { return a.kd(a.def[i] + c); };
    uint32_t d = dreg;

    switch (in.op) {
    case ir::Op::kMov: case ir::Op::kI2F: case ir::Op::kU2F:
        finish(vec(isa::kVMov, d, mask, S(0)));
        break;
    case ir::Op::kINeg: {
        Opnd s = S(0);
        s.neg = true;
        finish(vec(isa::kVMov, d, mask, s));
        break;
    }
    case ir::Op::kIAbs: {
        Opnd s = S(0);
        s.abs = true;
        finish(vec(isa::kVMov, d, mask, s));
        break;
    }
    case ir::Op::kSel: {
        d = out_reg(true, false);
        Opnd c = S(0), x = S(1), y = S(2);
        Inst t = vec(isa::kVMov, kNone, mask, c);
        t.cc_set = true;
        put(t);
        Inst m0 = vec(isa::kVMov, d, mask, y), m1 = vec(isa::kVMov, d, mask, x);
        m0.pred = m1.pred = m1.partial = true;
        m0.cond = isa::kEq, m1.cond = isa::kNe;
        m0.sat = m1.sat = in.dst.sat;
        // the first write ends the old value unless a source still needs it
        m0.partial = (x.file == File::kReg && x.index == d) || (y.file == File::kReg && y.index == d);
        put(m0);
        put(m1);
        break;
    }
    case ir::Op::kAdd: case ir::Op::kIAdd:
        finish(vec(isa::kVAdd, d, mask, S(0), {}, S(1)));
        break;
    case ir::Op::kISub: {
        Opnd b = S(1);
        if (b.file == File::kImm) for (uint32_t& v : b.imm) v ^= 0x80000000u;
        else b.neg = true;
        finish(vec(isa::kVAdd, d, mask, S(0), {}, b));
        break;
    }
    case ir::Op::kMul: case ir::Op::kIMul: finish(vec(isa::kVMul, d, mask, S(0), S(1))); break;
    case ir::Op::kMad: finish(vec(isa::kVMad, d, mask, S(0), S(1), S(2))); break;
    case ir::Op::kDp3: finish(vec(isa::kVDp3, d, mask, S(0), S(1))); break;
    case ir::Op::kDp4: finish(vec(isa::kVDp4, d, mask, S(0), S(1))); break;
    case ir::Op::kDp2: {
        Opnd x = S(0), y = S(1);
        const uint32_t t = reg();
        Opnd xy = x, yy = y, xx = x, yx = y;
        if (x.file == File::kImm) xy.imm[0] = x.imm[1];
        if (y.file == File::kImm) yy.imm[0] = y.imm[1];
        xy.swz = rep(ir::swz_comp(x.swz, 1)), yy.swz = rep(ir::swz_comp(y.swz, 1));
        xx.swz = rep(ir::swz_comp(x.swz, 0)), yx.swz = rep(ir::swz_comp(y.swz, 0));
        if (x.file == File::kImm) for (uint32_t& v : xx.imm) v = x.imm[0];
        if (y.file == File::kImm) for (uint32_t& v : yx.imm) v = y.imm[0];
        put(vec(isa::kVMul, t, 1, xy, yy));
        finish(vec(isa::kVMad, d, mask, xx, yx, regop(t, rep(0))));
        break;
    }
    case ir::Op::kMin: case ir::Op::kMax:
        if (sat_fold[i] == 2) {
            const ir::Inst& pv = m.code[i - 1];
            const uint32_t pk = pv.src[0].file == ir::File::kImm ? 1 : 0, ik = in.src[0].file == ir::File::kImm ? 1 : 0;
            Opnd o = src(i - 1, pk, true);
            uint8_t swz = 0;
            for (uint32_t p = 0; p < 4; ++p)
                swz |= static_cast<uint8_t>(ir::swz_comp(pv.src[pk].swizzle, ir::swz_comp(in.src[ik].swizzle, static_cast<uint8_t>(p)))
                                            << (2 * p));
            o.swz = swz;
            Inst x = vec(isa::kVMov, d, mask, o);
            x.sat = true;
            x.exp = exp;
            put(x);
            break;
        }
        finish(vec(in.op == ir::Op::kMin ? isa::kVMin : isa::kVMax, d, mask, S(0), S(1)));
        break;
    case ir::Op::kIMin: case ir::Op::kUMin: finish(vec(isa::kVMin, d, mask, S(0), S(1))); break;
    case ir::Op::kIMax: case ir::Op::kUMax: finish(vec(isa::kVMax, d, mask, S(0), S(1))); break;
    case ir::Op::kFloor: finish(vec(isa::kVFlr, d, mask, S(0))); break;
    case ir::Op::kFract: finish(vec(isa::kVFrc, d, mask, S(0))); break;
    case ir::Op::kSign: finish(vec(isa::kVSsg, d, mask, S(0))); break;
    case ir::Op::kCeil: {
        Opnd x = S(0);
        x.neg = !x.neg;
        if (x.file == File::kImm) {
            x.neg = false;
            for (uint32_t& v : x.imm) v ^= 0x80000000u;
        }
        const uint32_t t = reg();
        put(vec(isa::kVFlr, t, mask, x));
        Opnd r = regop(t);
        r.neg = true;
        finish(vec(isa::kVMov, d, mask, r));
        break;
    }
    case ir::Op::kTrunc: case ir::Op::kF2I: {
        Opnd x = S(0), ax = x;
        if (ax.file == File::kImm) for (uint32_t& v : ax.imm) v &= 0x7fffffffu;
        else ax.abs = true, ax.neg = false;
        const uint32_t t = reg(), g = reg();
        put(vec(isa::kVFlr, t, mask, ax));
        put(vec(isa::kVSsg, g, mask, x));
        finish(vec(isa::kVMul, d, mask, regop(t), regop(g)));
        break;
    }
    case ir::Op::kF2U: {
        const uint32_t t = reg();
        put(vec(isa::kVMax, t, mask, S(0), immop(0.0f)));
        finish(vec(isa::kVFlr, d, mask, regop(t)));
        break;
    }
    case ir::Op::kRound: { // half to even: floor + (f > 0.5 || (f == 0.5 && floor odd))
        Opnd x = S(0);
        const uint32_t r = reg(), f = reg(), g = reg(), e = reg(), h = reg(), t = reg();
        put(vec(isa::kVFlr, r, mask, x));
        put(vec(isa::kVFrc, f, mask, x));
        put(vec(isa::kVSgt, g, mask, regop(f), immop(0.5f)));
        put(vec(isa::kVSeq, e, mask, regop(f), immop(0.5f)));
        put(vec(isa::kVMul, h, mask, regop(r), immop(0.5f)));
        put(vec(isa::kVFrc, h, mask, regop(h)));
        put(vec(isa::kVMul, e, mask, regop(e), regop(h)));
        put(vec(isa::kVMad, t, mask, regop(e), immop(2.0f), regop(g)));
        finish(vec(isa::kVAdd, d, mask, regop(r), {}, regop(t)));
        break;
    }
    case ir::Op::kSlt: case ir::Op::kILt: case ir::Op::kULt: finish(vec(isa::kVSlt, d, mask, S(0), S(1))); break;
    case ir::Op::kSge: case ir::Op::kIGe: case ir::Op::kUGe: finish(vec(isa::kVSge, d, mask, S(0), S(1))); break;
    case ir::Op::kSle: finish(vec(isa::kVSle, d, mask, S(0), S(1))); break;
    case ir::Op::kSgt: finish(vec(isa::kVSgt, d, mask, S(0), S(1))); break;
    case ir::Op::kSeq: case ir::Op::kIEq: finish(vec(isa::kVSeq, d, mask, S(0), S(1))); break;
    case ir::Op::kSne: case ir::Op::kINe: finish(vec(isa::kVSne, d, mask, S(0), S(1))); break;
    case ir::Op::kShl: case ir::Op::kIShr: case ir::Op::kUShr: {
        if (in.src[1].file != ir::File::kImm) return fail("shift by a variable count");
        if (sign_test(m, in)) {
            finish(vec(isa::kVSlt, d, mask, S(0), immop(0.0f)));
            break;
        }
        Opnd x = S(0), k = immop(0.0f);
        for (uint32_t p = 0; p < 4; ++p) {
            const uint32_t n = m.imm[in.src[1].index * 4 + ir::swz_comp(in.src[1].swizzle, static_cast<uint8_t>(p))] & 31;
            k.imm[p] = fbits(in.op == ir::Op::kShl ? static_cast<float>(1u << n) : 1.0f / static_cast<float>(1u << n));
        }
        if (in.op == ir::Op::kShl) {
            finish(vec(isa::kVMul, d, mask, x, k));
        } else {
            const uint32_t t = reg();
            put(vec(isa::kVMul, t, mask, x, k));
            finish(vec(isa::kVFlr, d, mask, regop(t)));
        }
        break;
    }
    case ir::Op::kNot: {
        Opnd x = S(0), one = immop(0.0f);
        x.neg = true;
        for (uint32_t c = 0; c < 4; ++c) one.imm[c] = fbits(kd_dst(c) == kB ? 1.0f : -1.0f);
        finish(vec(isa::kVAdd, d, mask, x, {}, one));
        break;
    }
    case ir::Op::kAnd: case ir::Op::kOr: case ir::Op::kXor: {
        const int ik = in.src[1].file == ir::File::kImm ? 1 : in.src[0].file == ir::File::kImm ? 0 : -1;
        bool booleans = true;
        for (uint32_t c = 0; c < 4; ++c)
            if ((mask >> c & 1) && kd_dst(c) != kB) booleans = false;
        if (ik < 0) {
            if (!booleans) return fail("bitwise operation on integers");
            const uint8_t op = in.op == ir::Op::kAnd ? isa::kVMul : in.op == ir::Op::kOr ? isa::kVMax : isa::kVSne;
            finish(vec(op, d, mask, S(0), S(1)));
            break;
        }
        Opnd x = S(static_cast<uint32_t>(1 - ik)), k = S(static_cast<uint32_t>(ik));
        if (!booleans) { // b & K: K where b is true, in the kind of the result
            if (in.op != ir::Op::kAnd) return fail("bitwise operation on integers");
            for (uint32_t c = 0; c < 4; ++c)
                if ((mask >> c & 1) && !finite(k.imm[c])) return fail("bitwise operation on integers");
        }
        const uint8_t op = in.op == ir::Op::kAnd ? isa::kVMul : in.op == ir::Op::kOr ? isa::kVMax : isa::kVSne;
        finish(vec(op, d, mask, x, k));
        break;
    }
    case ir::Op::kDiv: {
        Opnd x = S(0), y = S(1);
        if (y.file == File::kImm) {
            bool ok = true;
            for (uint32_t p = 0; p < 4; ++p) {
                if (!(mask >> p & 1)) continue;
                const float r = 1.0f / bitsf(y.imm[p]);
                if (!finite(fbits(r)) || !finite(y.imm[p])) ok = false;
                y.imm[p] = fbits(r);
            }
            if (ok) {
                finish(vec(isa::kVMul, d, mask, x, y));
                break;
            }
            y = S(1);
        }
        const uint32_t t = reg();
        uint8_t done = 0;
        for (uint32_t p = 0; p < 4; ++p) {
            if (!(mask >> p & 1) || (done >> p & 1)) continue;
            uint8_t grp = 0;
            for (uint32_t q = p; q < 4; ++q)
                if ((mask >> q & 1) && ir::swz_comp(y.swz, static_cast<uint8_t>(q)) == ir::swz_comp(y.swz, static_cast<uint8_t>(p)) &&
                    (y.file != File::kImm || y.imm[q] == y.imm[p]))
                    grp |= static_cast<uint8_t>(1u << q);
            done |= grp;
            Opnd c = y;
            c.swz = rep(ir::swz_comp(y.swz, static_cast<uint8_t>(p)));
            if (c.file == File::kImm) for (uint32_t& v : c.imm) v = y.imm[p];
            put(sca(isa::kSRcp, t, grp, c));
        }
        finish(vec(isa::kVMul, d, mask, x, regop(t)));
        break;
    }
    case ir::Op::kRcp: case ir::Op::kRsq: case ir::Op::kExp2: case ir::Op::kLog2: case ir::Op::kSin: case ir::Op::kCos:
    case ir::Op::kSqrt: case ir::Op::kPow: {
        const uint8_t op = in.op == ir::Op::kRcp ? isa::kSRcp : in.op == ir::Op::kRsq ? isa::kSRsq
                         : in.op == ir::Op::kExp2 ? isa::kSEx2 : in.op == ir::Op::kLog2 ? isa::kSLg2
                         : in.op == ir::Op::kSin ? isa::kSSin : in.op == ir::Op::kCos ? isa::kSCos : 0;
        Opnd x = S(0), y = in.op == ir::Op::kPow ? S(1) : Opnd{};
        uint8_t done = 0;
        uint32_t groups = 0;
        for (uint32_t p = 0; p < 4; ++p)
            if ((mask >> p & 1)) ++groups;
        d = out_reg(false, groups > 1);
        auto same = [&](const Opnd& o, uint32_t p, uint32_t q) {
            if (o.file == File::kNone) return true;
            if (o.file == File::kImm) return o.imm[p] == o.imm[q];
            return ir::swz_comp(o.swz, static_cast<uint8_t>(p)) == ir::swz_comp(o.swz, static_cast<uint8_t>(q));
        };
        auto at = [&](const Opnd& o, uint32_t p) {
            Opnd c = o;
            c.swz = rep(ir::swz_comp(o.swz, static_cast<uint8_t>(p)));
            if (c.file == File::kImm) for (uint32_t& v : c.imm) v = o.imm[p];
            return c;
        };
        Inst last;
        bool have = false;
        for (uint32_t p = 0; p < 4; ++p) {
            if (!(mask >> p & 1) || (done >> p & 1)) continue;
            uint8_t grp = 0;
            for (uint32_t q = p; q < 4; ++q)
                if ((mask >> q & 1) && same(x, p, q) && same(y, p, q)) grp |= static_cast<uint8_t>(1u << q);
            done |= grp;
            if (have) {
                last.sat = in.dst.sat;
                last.exp = via ? isa::kNoExport : exp;
                put(last);
            }
            if (in.op == ir::Op::kSqrt) {
                const uint32_t t = reg();
                put(sca(isa::kSRsq, t, 1, at(x, p)));
                last = sca(isa::kSRcp, d, grp, regop(t, rep(0)));
            } else if (in.op == ir::Op::kPow) {
                const uint32_t t = reg();
                put(sca(isa::kSLg2, t, 1, at(x, p)));
                put(vec(isa::kVMul, t, 1, regop(t, rep(0)), at(y, p)));
                last = sca(isa::kSEx2, d, grp, regop(t, rep(0)));
            } else {
                last = sca(op, d, grp, at(x, p));
            }
            have = true;
        }
        last.sat = in.dst.sat;
        last.exp = via ? isa::kNoExport : exp;
        if (via) {
            put(last);
            Inst mv = vec(isa::kVMov, final_reg, mask, regop(d));
            via = false;
            d = final_reg;
            finish(mv);
            break;
        }
        // export through the scalar unit writes only the group's components
        if (exp != isa::kNoExport) last.exp = exp;
        put(last);
        break;
    }
    case ir::Op::kIDiv: case ir::Op::kUDiv: case ir::Op::kIMod: case ir::Op::kUMod:
        return fail("integer division");
    default:
        return fail("operation the vertex processor does not have");
    }
    if (via && in.op == ir::Op::kSel) { // predicated result to its export or register
        Inst mv = vec(isa::kVMov, final_reg, mask, regop(d));
        mv.exp = exp;
        put(mv);
    }
    // Relative write: the element is selected by condition code tests, out of range writes are dropped
    if (in.dst.rel != ir::kNoRel) {
        const ir::TempArray* arr = nullptr;
        for (const ir::TempArray& t : m.arrays)
            if (in.dst.index >= t.first && in.dst.index < t.first + t.len) arr = &t;
        const uint32_t r = a.vreg(a.use[i * kUses + 15]);
        for (uint32_t j = 0; j < arr->len; ++j) {
            Inst t = vec(isa::kVAdd, kNone, mask, regop(r, rep(in.dst.rel_comp)), {},
                         immop(static_cast<float>(static_cast<int32_t>(in.dst.index - arr->first) - static_cast<int32_t>(j))));
            t.cc_set = true;
            put(t);
            Inst mv = vec(isa::kVMov, a.vreg((arr->first + j) * 4), mask, regop(final_reg));
            mv.pred = mv.partial = true, mv.cond = isa::kEq;
            put(mv);
        }
    }
    return !why;
}

// Condition updates fold into the instruction that computes the tested value when nothing else reads it
void fold_tests(lir::Code& code) {
    Vec<uint32_t> reads;
    if (!reads.resize(code.regs)) return;
    for (const Inst& x : code.insts)
        for (uint32_t k = 0; k < 3; ++k)
            if (x.s[k].file == File::kReg && lir::need(x, k)) ++reads[x.s[k].index];
    for (size_t j = 1; j < code.insts.size(); ++j) {
        Inst& t = code.insts[j];
        Inst& p = code.insts[j - 1];
        if (!(t.kind == Kind::kVec && t.op == isa::kVMov && t.cc_set && t.mask == 1 && t.s[0].file == File::kReg &&
              !t.s[0].neg && !t.s[0].abs))
            continue;
        const uint8_t c = ir::swz_comp(t.s[0].swz, 0);
        if (p.kind != Kind::kVec || p.op == isa::kVArl || p.pred || p.cc_set || p.sat || p.exp != isa::kNoExport ||
            p.dst != t.s[0].index || p.mask != (1u << c) || reads[p.dst] != 1)
            continue;
        if (j + 1 >= code.insts.size() || code.insts[j + 1].kind != Kind::kBra) continue;
        p.cc_set = true, p.dst = kNone;
        code.insts[j + 1].cc_swz = rep(c);
        for (size_t q = j + 1; q < code.insts.size(); ++q) code.insts[q - 1] = code.insts[q];
        code.insts.pop();
    }
}

// A move to an export of the register the previous operation wrote for it alone: that operation writes the export
void fold_exports(lir::Code& code) {
    Vec<uint32_t> reads;
    if (!reads.resize(code.regs)) return;
    for (const Inst& x : code.insts) {
        for (uint32_t k = 0; k < 3; ++k)
            if (x.s[k].file == File::kReg && lir::need(x, k)) ++reads[x.s[k].index];
        if (lir::writes_reg(x) && x.partial) ++reads[x.dst];
    }
    size_t o = 0;
    for (size_t j = 0; j < code.insts.size(); ++j) {
        const Inst& t = code.insts[j];
        if (o && t.kind == Kind::kVec && t.op == isa::kVMov && t.exp != isa::kNoExport && t.dst == kNone && !t.pred &&
            !t.cc_set && t.s[0].file == File::kReg && !t.s[0].neg && !t.s[0].abs) {
            Inst& p = code.insts[o - 1];
            bool ok = (p.kind == Kind::kSca || (p.kind == Kind::kVec && p.op != isa::kVArl)) && lir::writes_reg(p) && !p.pred &&
                      !p.partial && !p.cc_set && p.exp == isa::kNoExport && p.dst == t.s[0].index && reads[p.dst] == 1 &&
                      p.mask == t.mask && (!p.sat || t.sat);
            for (uint32_t c = 0; c < 4 && ok; ++c)
                if (t.mask >> c & 1) ok = ir::swz_comp(t.s[0].swz, static_cast<uint8_t>(c)) == c;
            if (ok) {
                p.exp = t.exp, p.sat = t.sat, p.dst = kNone;
                continue;
            }
        }
        code.insts[o++] = code.insts[j];
    }
    while (code.insts.size() > o) code.insts.pop();
}

bool exports_list(const ir::Module& m, const Target& t, Program& out, Vec<uint8_t>& exp_of, const char** why) {
    bool psize = false;
    for (const ir::Io& o : m.outputs) psize = psize || o.sem == ir::Sem::kPointSize;
    Export pos;
    pos.sem = ir::Sem::kPosition;
    out.exports.push(pos);
    if (psize) {
        Export e;
        e.sem = ir::Sem::kPointSize;
        out.exports.push(e);
        out.writes_psize = true;
    }
    for (const ir::Io& o : m.outputs) {
        uint8_t e = 0;
        switch (o.sem) {
        case ir::Sem::kPosition: e = kPositionExport; break;
        case ir::Sem::kPointSize: e = kPointSizeExport; break;
        case ir::Sem::kGeneric: case ir::Sem::kColor: case ir::Sem::kBackColor: case ir::Sem::kTexCoord:
        case ir::Sem::kFog: case ir::Sem::kClipDist: {
            if (out.exports.size() >= t.exports) return *why = "more vertex exports than the hardware has", false;
            Export x;
            x.sem = o.sem, x.index = o.index;
            e = static_cast<uint8_t>(out.exports.size());
            out.exports.push(x);
            break;
        }
        default: return *why = "vertex output the hardware does not have", false;
        }
        exp_of.push(e);
    }
    return true;
}

// Fixed NV4x / NV3x result registers; clip distances arrive lowered by lower_clip()
bool exports_fixed(const ir::Module& m, const Target& t, Program& out, Vec<uint8_t>& exp_of, const char** why) {
    const bool nv30 = t.outputs == Outputs::kNv30;
    if (!out.exports.resize(t.exports)) return *why = "out of memory", false;
    out.exports[kPositionExport].sem = ir::Sem::kPosition;
    uint32_t used = 0;
    for (const ir::Io& o : m.outputs) {
        uint8_t r = 0;
        switch (o.sem) {
        case ir::Sem::kPosition: r = kPositionExport; break;
        case ir::Sem::kColor: case ir::Sem::kBackColor:
            if (o.index > 1) return *why = "vertex output the hardware does not have", false;
            r = static_cast<uint8_t>(((o.sem == ir::Sem::kColor) != nv30 ? 1 : 3) + o.index);
            break;
        case ir::Sem::kFog: case ir::Sem::kPointSize:
            if (o.index || (o.mask & ~1u)) return *why = "fog or point size beyond .x", false;
            r = o.sem == ir::Sem::kFog ? kNv40Fog : kNv40PointSize;
            out.writes_psize = out.writes_psize || o.sem == ir::Sem::kPointSize;
            break;
        case ir::Sem::kClipDist: { // lowered: NV4x index 0 / 1 for distances 0-2 / 3-5, NV3x index = distance
            r = nv30 ? static_cast<uint8_t>(kNv30Clip + o.index) : o.index ? kNv40PointSize : kNv40Fog;
            Export& x = out.exports[r];
            x.clip = static_cast<uint8_t>(nv30 ? o.index : 3 * o.index), x.clip_comp = nv30 ? 0 : 1, x.clip_n = nv30 ? 1 : 3;
            if (nv30) x.sem = o.sem, x.index = o.index;
            exp_of.push(r);
            continue;
        }
        case ir::Sem::kGeneric: case ir::Sem::kTexCoord: {
            const uint8_t tc = texcoord_of(o.sem, o.index, t.texcoords);
            if (tc == kNoTexcoord) return *why = "more varyings than texcoords", false;
            r = static_cast<uint8_t>((nv30 ? kNv30Tex : kNv40Tex) + tc);
            break;
        }
        default: return *why = "vertex output the hardware does not have", false;
        }
        if (used >> r & 1) return *why = "two varyings in one texcoord", false;
        used |= 1u << r;
        out.exports[r].sem = o.sem, out.exports[r].index = o.index;
        exp_of.push(r);
    }
    return true;
}

bool exports(const ir::Module& m, const Target& t, Program& out, Vec<uint8_t>& exp_of, const char** why) {
    if (!(t.outputs == Outputs::kList ? exports_list : exports_fixed)(m, t, out, exp_of, why)) return false;
    for (const ir::Inst& in : m.code) {
        if (in.dst.file != ir::File::kOutput) continue;
        out.exports[exp_of[in.dst.index]].mask |= in.dst.mask;
        out.exports_written |= 1u << exp_of[in.dst.index];
    }
    for (const Export& x : out.exports)
        for (uint32_t c = x.clip_comp; x.clip != 0xff && c < x.clip_comp + x.clip_n; ++c)
            if (x.mask >> c & 1) out.clip_dists |= static_cast<uint8_t>(1u << (x.clip + c - x.clip_comp));
    if (t.outputs != Outputs::kNv40) return true;
    for (uint32_t r = 1; r < out.exports.size(); ++r) {
        const Export& x = out.exports[r];
        if (!x.mask) continue;
        if (r < kNv40Fog) out.result_en |= 1u << (r - 1);
        else if (r >= kNv40Tex) out.result_en |= result_en_texcoord(static_cast<uint8_t>(r - kNv40Tex));
        else if (x.mask & 1) out.result_en |= 1u << (r == kNv40Fog ? 4 : 5);
    }
    out.result_en |= static_cast<uint32_t>(out.clip_dists) * kResultEnClip0;
    return true;
}

// Clip distances to the result layout: those of keep (at most 6) packed into hardware slots 0-5 in their order, NV4x
// slots 0-2 to .yzw of kClipDist 0 and 3-5 to .yzw of kClipDist 1 (the fog and point size registers), NV3x slot j to
// .x of kClipDist j; the others dropped. Writes go to temps, copied before each return and at the end.
bool lower_clip(const ir::Module& in, const Target& t, uint8_t keep, ir::Module& out, uint8_t& written, const char** why) {
    const bool nv30 = t.outputs == Outputs::kNv30;
    if (__builtin_popcount(keep) > 6) return *why = "more than 6 clip distances", false;
    uint32_t from[2] = {kNone, kNone}; // the module's clip distance outputs
    written = 0;
    for (uint32_t k = 0; k < in.outputs.size(); ++k) {
        const ir::Io& io = in.outputs[k];
        if (io.sem != ir::Sem::kClipDist) continue;
        if (io.index > 1) return *why = "more than 8 clip distances", false;
        from[io.index] = k;
        written |= static_cast<uint8_t>(io.mask << (4 * io.index));
    }
    if (!out.copy_header(in)) return *why = "out of memory", false;
    const uint32_t tmp[2] = {out.temp(), out.temp()};
    uint8_t d = 0, slot[8]; // hardware slots written, the slot of each distance
    for (uint32_t i = 0; i < 8; ++i) {
        slot[i] = static_cast<uint8_t>(__builtin_popcount(keep & ((1u << i) - 1)));
        if ((keep & written) >> i & 1) d |= static_cast<uint8_t>(1u << slot[i]);
    }
    uint32_t src[2] = {from[0], from[1]};
    for (uint32_t k = 0; k < 2; ++k)
        if (src[k] != kNone) out.outputs[src[k]].mask = 0; // left without writes unless taken below
    uint32_t dst[6]; // output of each slot
    if (nv30) {
        for (uint32_t j = 0; j < 6; ++j) {
            dst[j] = kNone;
            if (!(d >> j & 1)) continue;
            if (j < 2 && src[j] != kNone) dst[j] = src[j], out.outputs[dst[j]].index = static_cast<uint8_t>(j), out.outputs[dst[j]].mask = 1;
            else dst[j] = out.output(ir::Sem::kClipDist, static_cast<uint8_t>(j), 1);
        }
    } else {
        for (uint32_t r = 0; r < 2; ++r) {
            const uint8_t m = static_cast<uint8_t>((d >> (3 * r) & 7) << 1);
            if (m && src[r] == kNone) src[r] = out.output(ir::Sem::kClipDist, static_cast<uint8_t>(r), 0);
            if (src[r] != kNone) out.outputs[src[r]].mask = m;
        }
        for (uint32_t j = 0; j < 6; ++j) dst[j] = src[j / 3];
    }
    auto copy = [&] {
        for (uint32_t i = 0; i < 8; ++i) {
            if (!((keep & written) >> i & 1)) continue;
            const uint32_t j = slot[i];
            const uint8_t comp = nv30 ? 1u : static_cast<uint8_t>(2u << (j % 3));
            out.emit(ir::Op::kMov, ir::odst(dst[j], comp), ir::rsrc(tmp[i / 4], ir::swz_rep(static_cast<uint8_t>(i % 4))));
        }
    };
    for (const ir::Inst& x : in.code) {
        if (x.op == ir::Op::kRet) copy();
        ir::Inst y = x;
        if (y.dst.file == ir::File::kOutput && (y.dst.index == from[0] || y.dst.index == from[1])) {
            if (y.dst.rel != ir::kNoRel) return *why = "relatively addressed clip distances", false;
            y.dst.file = ir::File::kTemp, y.dst.index = tmp[y.dst.index == from[0] ? 0 : 1];
        }
        out.code.push(y);
    }
    copy();
    return !out.failed() || (*why = "out of memory", false);
}

// Copy of in where the attributes of fixes, fetched as integers, are normalized first as GL does (GL 4.6 section
// 2.3.5.1): snorm8 from 0..255 as max(s / 127, -1), unorm16 from -32768..32767 as u / 65535
bool lower_attribs(const ir::Module& in, uint32_t fixes, ir::Module& out, const char** why) {
    if (!out.copy_header(in)) return *why = "out of memory", false;
    Vec<uint32_t> tmp;
    for (uint32_t k = 0; k < in.inputs.size(); ++k) {
        const ir::Io& io = in.inputs[k];
        const uint32_t f = io.sem == ir::Sem::kGeneric ? attr_fix(fixes, io.index) : kFixNone;
        if (!tmp.push(f ? out.temp() : kNone)) return *why = "out of memory", false;
        if (!f) continue;
        const uint32_t t = tmp[k];
        const ir::Src x = ir::isrc(k);
        const uint8_t m = f == kFixUnorm16x2 ? 0x3 : 0xf; // components the fetch reads, the others are 0, 0, 1
        out.emit(ir::Op::kMov, ir::rdst(t), x);
        if (f == kFixSnorm8x4) {
            // the sign bit as floor(x / 128): x - 256 for 128..255
            out.emit(ir::Op::kMul, ir::rdst(t, m), x, ir::msrc(out.imm_f(1.0f / 128, 1.0f / 128, 1.0f / 128, 1.0f / 128)));
            out.emit(ir::Op::kFloor, ir::rdst(t, m), ir::rsrc(t));
            out.emit(ir::Op::kMad, ir::rdst(t, m), ir::rsrc(t), ir::msrc(out.imm_f(-256, -256, -256, -256)), x);
            out.emit(ir::Op::kDiv, ir::rdst(t, m), ir::rsrc(t), ir::msrc(out.imm_f(127, 127, 127, 127)));
            out.emit(ir::Op::kMax, ir::rdst(t, m), ir::rsrc(t), ir::msrc(out.imm_f(-1, -1, -1, -1)));
        } else {
            // negative values + 65536: floor(s / 32768) is -1 for them
            out.emit(ir::Op::kMul, ir::rdst(t, m), x, ir::msrc(out.imm_f(1.0f / 32768, 1.0f / 32768, 1.0f / 32768, 1.0f / 32768)));
            out.emit(ir::Op::kFloor, ir::rdst(t, m), ir::rsrc(t));
            out.emit(ir::Op::kMad, ir::rdst(t, m), ir::rsrc(t), ir::msrc(out.imm_f(-65536, -65536, -65536, -65536)), x);
            out.emit(ir::Op::kDiv, ir::rdst(t, m), ir::rsrc(t), ir::msrc(out.imm_f(65535, 65535, 65535, 65535)));
        }
    }
    for (const ir::Inst& x : in.code) {
        ir::Inst y = x;
        for (uint32_t k = 0; k < ir::op_info(y.op).srcs; ++k) {
            ir::Src& s = y.src[k];
            if (s.file != ir::File::kInput || tmp[s.index] == kNone) continue;
            if (s.rel != ir::kNoRel) return *why = "relatively addressed attribute with a conversion", false;
            s.file = ir::File::kTemp, s.index = tmp[s.index];
        }
        out.code.push(y);
    }
    return !out.failed() || (*why = "out of memory", false);
}

} // namespace

bool compile(const ir::Module& vs, const Target& t, Program& out, const char** why, uint8_t clip_keep, uint32_t attr_fixes) {
    const char* dummy = nullptr;
    if (!why) why = &dummy;
    *why = nullptr;
    out = Program{};
    if (vs.stage != ir::Stage::kVertex) return *why = "not a vertex shader", false;
    if (!vs.samplers.empty() || !vs.sbufs.empty() || !vs.images.empty())
        return *why = "textures, storage buffers and images in vertex shaders", false;
    for (const ir::Io& io : vs.inputs)
        if ((io.sem != ir::Sem::kGeneric && io.sem != ir::Sem::kInstanceId) || (io.sem == ir::Sem::kGeneric && io.index >= kAttribs))
            return *why = "vertex input the hardware does not have", false;
    for (const ir::Inst& in : vs.code)
        for (uint32_t k = 0; k < ir::op_info(in.op).srcs; ++k)
            if (in.src[k].file == ir::File::kOutput) return *why = "vertex output read back", false;
    bool clip = false;
    for (const ir::Io& io : vs.outputs) clip = clip || io.sem == ir::Sem::kClipDist;
    ir::Module fixed, lowered;
    if (attr_fixes && !lower_attribs(vs, attr_fixes, fixed, why)) return false;
    const ir::Module& in = attr_fixes ? fixed : vs;
    const bool lower = clip && t.outputs != Outputs::kList;
    uint8_t clip_src = 0;
    if (lower && !lower_clip(in, t, clip_keep, lowered, clip_src, why)) return false;
    const ir::Module& m = lower ? lowered : in;
    Vec<uint8_t> exp_of;
    if (!exports(m, t, out, exp_of, why)) return false;
    Front f(m);
    if (!f.run()) return *why = f.why, false;
    lir::Code code;
    Isel sel(m, f, code, out, t);
    sel.exp_of.swap(exp_of);
    if (!sel.run()) return *why = sel.why, false;
    fold_tests(code);
    fold_exports(code);
    for (uint32_t x = 0; x < out.exports.size(); ++x) out.exports[x].clamped = out.exports[x].mask && !sel.unsat[x];
    if (!out.consts.copy_from(sel.slots.list)) return *why = "out of memory", false;
    if (!lir::allocate(code, t.temps, why) || !lir::emit(code, t, out, why)) return false;
    out.clip_src = clip_src, out.clip_keep = clip_keep;
    return true;
}

} // namespace fb::nv::vp
