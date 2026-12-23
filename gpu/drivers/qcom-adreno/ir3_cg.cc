// Adreno a6xx/a7xx ir3 code generator for compute shaders: lowering of the shader IR
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

// Each IR component becomes a scalar virtual register. Operations the ISA lacks (integer division, the
// saturating float to integer conversions, bounds checked memory accesses) expand to sequences whose
// results do not depend on hardware behaviour outside of the documented ranges.

#include "drivers/qcom-adreno/ir3_cg_int.h"

namespace fb::adreno::ir3 {

namespace S = gpu::shader;
using cg::C;
using cg::I;
using cg::K;
using cg::kNoV;
using cg::Opnd;
using cg::R;
using cg::V;
using cg::VInst;

namespace {

constexpr uint32_t kMaxConstA7 = 512, kMaxConstA6 = 256; // compute const file in vec4 (Mesa ir3_compiler.c)
constexpr uint32_t kGprConstBase = 256;                  // ldg.a/stg.a const base: scalar number below this

bool int_cat2(Op op) {
    switch (op) {
    case Op::kAddU: case Op::kAddS: case Op::kSubU: case Op::kSubS: case Op::kCmpsU: case Op::kCmpsS:
    case Op::kMinU: case Op::kMinS: case Op::kMaxU: case Op::kMaxS: case Op::kAbsnegS: case Op::kAndB:
    case Op::kOrB: case Op::kNotB: case Op::kXorB: case Op::kMulU24: case Op::kMulS24: case Op::kMullU:
    case Op::kBfrevB: case Op::kClzS: case Op::kClzB: case Op::kShlB: case Op::kShrB: case Op::kAshrB:
    case Op::kCmpvU: case Op::kCmpvS: case Op::kCbitsB: return true;
    default: return false;
    }
}

// Mesa ir3_valid_immediate(): cat2 immediates are 10 bits, sign extended
bool small_imm(int32_t v) { return v >= -511 && v <= 511; }

uint32_t fbits(float f) { return __builtin_bit_cast(uint32_t, f); }

struct Group { // temps of overlapping arrays, kept in one wide virtual register
    uint32_t first, len, vreg;
};

class Lower {
public:
    Lower(const S::Module& m, Gen gen, cg::Prog& p, Compiled& out) : m_(m), gen_(gen), p_(p), out_(out) {}
    bool run();
    const char* err = nullptr;

private:
    const S::Module& m_;
    Gen gen_;
    cg::Prog& p_;
    Compiled& out_;
    gpu::Vec<uint32_t> temp_v_;   // IR temp component -> scalar vreg, kNoV until first use
    gpu::Vec<Group> groups_;
    gpu::Vec<uint32_t> in_v_;     // IR input component -> vreg of computed inputs
    uint32_t lid_v_[3] = {kNoV, kNoV, kNoV};
    uint32_t end_label_ = kNoV;
    bool oom_ = false;
    VInst sink_; // target of instructions that did not fit

    struct Cf {
        bool loop;
        uint32_t a, b; // if: else, endif; loop: head, exit
        bool has_else;
    };
    gpu::Vec<Cf> cf_;

    bool fail(const char* e) {
        if (!err) err = e;
        return false;
    }

    // Virtual registers and instructions ------------------------------------------------------
    uint32_t vnew(uint16_t width = 1, uint16_t align = 1, bool var = false) {
        cg::VReg r;
        r.width = width, r.align = align, r.var = var;
        oom_ |= !p_.vregs.push(r);
        return static_cast<uint32_t>(p_.vregs.size() - 1);
    }
    Opnd tmp() { return V(vnew()); }
    VInst& add(Op op) {
        VInst v;
        v.in.op = op;
        if (!p_.code.push(v)) {
            oom_ = true;
            return sink_ = VInst{};
        }
        return p_.code.back();
    }
    uint32_t label() { return p_.labels++; }
    void bind(uint32_t l) {
        VInst& v = add(Op::kNop);
        v.kind = VInst::kLabel, v.label = l;
    }
    void jump(uint32_t l) {
        VInst& v = add(Op::kJump);
        v.kind = VInst::kJump, v.label = l;
    }
    // Branch to l when p0.x is set, or when it is clear with inv
    void br(uint32_t l, bool inv) {
        VInst& v = add(Op::kBr);
        v.kind = VInst::kBr, v.label = l;
        v.s[0] = R(kRegP0), v.s[0].neg = inv;
    }

    // Const file --------------------------------------------------------------------------------
    uint32_t cimm(uint32_t value) {
        for (size_t i = 0; i < out_.imm.size(); ++i)
            if (out_.imm[i] == value) return out_.imm_slot * 4 + static_cast<uint32_t>(i);
        oom_ |= !out_.imm.push(value);
        return out_.imm_slot * 4 + static_cast<uint32_t>(out_.imm.size() - 1);
    }
    Opnd cf(float f) { return C(cimm(fbits(f))); }
    Opnd cu(uint32_t u) { return C(cimm(u)); }

    // Operand legalization ----------------------------------------------------------------------
    static bool gpr_like(const Opnd& o) { return o.k == K::kV || (o.k == K::kR && o.n < cg::kFullScalars); }
    static bool shared_or_const(const Opnd& o) { return o.k == K::kC || (o.k == K::kR && o.n >= cg::kFullScalars); }
    Opnd as_const(const Opnd& o) {
        if (o.k != K::kI) return o;
        Opnd c = C(cimm(static_cast<uint32_t>(o.imm)));
        c.neg = o.neg, c.abs = o.abs;
        return c;
    }
    // A GPR copy; float modifiers are applied by absneg.f
    Opnd to_gpr(const Opnd& o) {
        if (gpr_like(o) && !o.neg && !o.abs) return o;
        Opnd t = tmp();
        if (o.neg || o.abs) {
            alu1(Op::kAbsnegF, t, o);
        } else {
            mov(t, o);
        }
        return t;
    }

    void mov(Opnd d, Opnd s, Type st = Type::kU32, Type dt = Type::kU32) {
        VInst& v = add(Op::kMov);
        v.in.src_type = st, v.in.type = dt;
        // integer to float rounds to nearest even; field 0 is toward zero (Mesa ir3_compiler_nir.c, rtne)
        if (dt == Type::kF32 && (st == Type::kU32 || st == Type::kS32)) v.in.round = 1;
        s.neg = s.abs = false;
        v.d = d, v.s[0] = s;
    }
    void alu1(Op op, Opnd d, Opnd a, bool sat = false) {
        if (a.k == K::kI && (!int_cat2(op) || !small_imm(a.imm))) a = as_const(a);
        VInst& v = add(op);
        v.in.sat = sat;
        v.d = d, v.s[0] = a;
    }
    void alu2(Op op, Opnd d, Opnd a, Opnd b, Cond cond = Cond::kLt, bool sat = false) {
        const bool in = int_cat2(op);
        if (a.k == K::kI && (!in || !small_imm(a.imm))) a = as_const(a);
        if (b.k == K::kI && (!in || !small_imm(b.imm))) b = as_const(b);
        // Mesa ir3_valid_flags(): not both sources const or shared, not both immediate
        if ((shared_or_const(a) && shared_or_const(b)) || (a.k == K::kI && b.k == K::kI)) b = to_gpr(b);
        VInst& v = add(op);
        v.in.cond = cond, v.in.sat = sat;
        v.d = d, v.s[0] = a, v.s[1] = b;
    }
    // cat3: the second source is a GPR, the others GPR or const, only mad.f takes (neg), none (abs)
    void alu3(Op op, Opnd d, Opnd a, Opnd b, Opnd c, bool sat = false) {
        const bool fneg = op == Op::kMadF32;
        auto fix = [&](Opnd o) {
            if (o.abs || (o.neg && !fneg)) o = to_gpr(o);
            return as_const(o);
        };
        a = fix(a), b = fix(b), c = fix(c);
        if (!gpr_like(b)) {
            const bool commutes = op == Op::kMadF32 || op == Op::kMadU24 || op == Op::kMadS24;
            if (commutes && gpr_like(a)) {
                Opnd t = a;
                a = b, b = t;
            } else {
                b = to_gpr(b);
            }
        }
        VInst& v = add(op);
        v.in.sat = sat;
        v.d = d, v.s[0] = a, v.s[1] = b, v.s[2] = c;
    }
    void sfu(Op op, Opnd d, Opnd a) {
        if (!gpr_like(a)) {
            Opnd t = tmp();
            mov(t, a);
            t.neg = a.neg, t.abs = a.abs;
            a = t;
        }
        VInst& v = add(op);
        v.d = d, v.s[0] = a;
    }
    Opnd sel(Opnd t, Opnd cond, Opnd f) {
        Opnd d = tmp();
        alu3(Op::kSelB32, d, t, cond, f);
        return d;
    }
    void sel_to(Opnd d, Opnd t, Opnd cond, Opnd f) { alu3(Op::kSelB32, d, t, cond, f); }
    Opnd op2(Op op, Opnd a, Opnd b, Cond cond = Cond::kLt) {
        Opnd d = tmp();
        alu2(op, d, a, b, cond);
        return d;
    }
    Opnd cvt(Opnd a, Type st, Type dt) {
        Opnd d = tmp();
        mov(d, to_gpr(a), st, dt);
        return d;
    }
    void sat_fix(Opnd d) { alu2(Op::kMaxF, d, d, d, Cond::kLt, true); }

    // a * b modulo 2^32 from 16-bit multiplies (Mesa ir3_nir_imul.py)
    void imul(Opnd d, Opnd a, Opnd b) {
        a = to_gpr(a), b = to_gpr(b);
        Opnd lo = op2(Op::kMullU, a, b);
        Opnd t = tmp();
        alu3(Op::kMadshM16, t, a, b, lo);
        alu3(Op::kMadshM16, d, b, a, t);
    }
    // Unsigned division by a reciprocal estimate below 1/d: the quotient estimates never exceed the
    // quotient, two remainder steps make it exact for reciprocals within 8 ulp. Gives 0 for d = 0.
    void udiv(Opnd q, Opnd rem, Opnd n, Opnd d) {
        n = to_gpr(n), d = to_gpr(d);
        Opnd fd = cvt(d, Type::kU32, Type::kF32);
        Opnd r = tmp();
        sfu(Op::kRcp, r, fd);
        Opnd r2 = op2(Op::kSubU, r, I(16));
        Opnd p = op2(Op::kMulF, cvt(n, Type::kU32, Type::kF32), r2);
        Opnd q0 = cvt(p, Type::kF32, Type::kU32);
        Opnd t = tmp();
        imul(t, q0, d);
        Opnd r0 = op2(Op::kSubU, n, t);
        Opnd p1 = op2(Op::kMulF, cvt(r0, Type::kU32, Type::kF32), r2);
        Opnd qq = op2(Op::kAddU, q0, cvt(p1, Type::kF32, Type::kU32));
        Opnd t2 = tmp();
        imul(t2, qq, d);
        Opnd rr = op2(Op::kSubU, n, t2);
        for (int k = 0; k < 2; ++k) {
            Opnd ge = op2(Op::kCmpsU, rr, d, Cond::kGe);
            qq = op2(Op::kAddU, qq, ge);
            rr = sel(op2(Op::kSubU, rr, d), ge, rr);
        }
        Opnd z = op2(Op::kCmpsU, d, I(0), Cond::kEq);
        if (q.k != K::kNone) sel_to(q, cu(0), z, qq);
        if (rem.k != K::kNone) sel_to(rem, cu(0), z, rr);
    }

    // IR operands --------------------------------------------------------------------------------
    bool find_group(uint32_t t, const Group*& g, uint32_t& lo, uint32_t& hi) const {
        for (const S::TempArray& a : m_.arrays)
            if (t >= a.first && t < a.first + a.len) {
                for (const Group& gr : groups_)
                    if (a.first >= gr.first && a.first < gr.first + gr.len) {
                        g = &gr, lo = a.first, hi = a.first + a.len;
                        return true;
                    }
            }
        return false;
    }
    Opnd var(uint32_t t, uint32_t c) {
        const Group* g;
        uint32_t lo, hi;
        if (find_group(t, g, lo, hi)) return V(g->vreg, (t - g->first) * 4 + c);
        uint32_t& v = temp_v_[t * 4 + c];
        if (v == kNoV) v = vnew(1, 1, true);
        return V(v);
    }
    uint32_t cbuf_slot(uint16_t binding) const {
        for (const CbufRange& c : out_.cbufs)
            if (c.binding == binding) return c.slot;
        return kNoSlot;
    }
    uint32_t cbuf_vec4s(uint16_t binding) const {
        for (const CbufRange& c : out_.cbufs)
            if (c.binding == binding) return c.vec4s;
        return 0;
    }
    // r[a0.x] form: a0.x = index * 4 from a 32-bit index (Mesa ir3_context.c create_addr0)
    void set_a0(Opnd index4) {
        Opnd h = tmp();
        p_.vregs[h.n].limit = 128;
        h.half = true;
        mov(h, to_gpr(index4), Type::kU32, Type::kS16);
        mov(R(kRegA0), h, Type::kS16, Type::kS16);
    }
    // Index of a relative access and whether it is in [0, len): out of range reads give 0
    void rel_index(const S::Src& s, uint32_t base, uint32_t len, Opnd& e, Opnd& ok) {
        Opnd idx = src_raw_comp(s.rel, s.rel_comp);
        e = op2(Op::kAddU, idx, I(static_cast<int32_t>(s.index - base)));
        ok = op2(Op::kCmpsU, e, cu(len), Cond::kLt);
    }
    Opnd input(uint32_t i, uint32_t c) {
        const S::Io& io = m_.inputs[i];
        switch (io.sem) {
        case S::Sem::kLocalId: return c < 3 ? V(lid_v_[c]) : I(0);
        case S::Sem::kGroupId: return c < 3 ? R(kWorkGroupIdReg + c) : I(0);
        case S::Sem::kNumGroups: return C(out_.groups_slot * 4 + c);
        default: {
            const uint32_t v = in_v_[i * 4 + c];
            return v == kNoV ? I(0) : V(v);
        }
        }
    }
    Opnd src_raw_comp(uint32_t temp, uint32_t comp) { return var(temp, comp); }
    // Component c of a source; float modifiers are left in the operand when fmods is set
    Opnd src(const S::Src& s, uint32_t c, bool fmods) {
        const uint8_t sc = S::swz_comp(s.swizzle, static_cast<uint8_t>(c));
        Opnd o;
        switch (s.file) {
        case S::File::kTemp:
            if (s.rel != S::kNoRel) {
                const Group* g;
                uint32_t lo, hi;
                if (!find_group(s.index, g, lo, hi)) {
                    fail("relative temp outside of an array");
                    return I(0);
                }
                Opnd e, ok;
                rel_index(s, lo, hi - lo, e, ok);
                // Out of range reads take the spare element at the end of the group
                Opnd e2 = sel(e, ok, cu(g->len));
                set_a0(op2(Op::kShlB, e2, I(2)));
                Opnd t = tmp(), rv;
                rv.k = K::kRelV, rv.n = g->vreg, rv.off = (lo - g->first) * 4 + sc;
                mov(t, rv);
                o = sel(t, ok, cu(0));
            } else {
                o = var(s.index, sc);
            }
            break;
        case S::File::kInput: o = input(s.index, sc); break;
        case S::File::kConst: {
            const uint32_t slot = cbuf_slot(s.buf);
            if (slot == kNoSlot) {
                fail("constant buffer not declared");
                return I(0);
            }
            if (s.rel != S::kNoRel) {
                Opnd e, ok;
                rel_index(s, 0, cbuf_vec4s(s.buf), e, ok);
                Opnd e2 = sel(e, ok, cu(0));
                Opnd a = tmp();
                alu3(Op::kMadU24, a, e2, to_gpr(I(4)), cu(slot * 4));
                set_a0(a);
                Opnd t = tmp(), rc;
                rc.k = K::kRelC, rc.imm = sc;
                mov(t, rc);
                o = sel(t, ok, cu(0));
            } else {
                o = C((slot + s.index) * 4 + sc);
            }
            break;
        }
        case S::File::kImm: o = I(static_cast<int32_t>(m_.imm[s.index * 4 + sc])); break;
        default: fail("unsupported source file"); return I(0);
        }
        if (fmods) o.abs = s.abs, o.neg = s.neg;
        return o;
    }
    // The raw bits with abs (clear the sign) and neg (flip it) applied as bit operations
    Opnd src_bits(const S::Src& s, uint32_t c) {
        Opnd o = src(s, c, false);
        if (!s.abs && !s.neg) return o;
        Opnd t = tmp();
        if (s.abs && s.neg) alu2(Op::kOrB, t, o, cu(0x80000000u));
        else if (s.abs) alu2(Op::kAndB, t, o, cu(0x7fffffffu));
        else alu2(Op::kXorB, t, o, cu(0x80000000u));
        return t;
    }

    // Destination handling -------------------------------------------------------------------
    bool overlaps(const S::Inst& in) const {
        if (in.dst.file != S::File::kTemp) return false;
        if (in.dst.rel != S::kNoRel) return true;
        const Group* gd;
        uint32_t lo, hi;
        const bool darr = find_group(in.dst.index, gd, lo, hi);
        const uint32_t ns = S::op_info(in.op).srcs;
        for (uint32_t k = 0; k < ns && k < 3; ++k) {
            const S::Src& s = in.src[k];
            if (s.file != S::File::kTemp) continue;
            if (s.index == in.dst.index) return true;
            const Group* gs;
            if (darr && find_group(s.index, gs, lo, hi) && gs == gd) return true;
            if (s.rel != S::kNoRel && s.rel == in.dst.index) return true;
        }
        return false;
    }
    void store_dst(const S::Dst& d, uint32_t c, Opnd v) {
        if (d.rel == S::kNoRel) {
            mov(var(d.index, c), v);
            return;
        }
        const Group* g;
        uint32_t lo, hi;
        if (!find_group(d.index, g, lo, hi)) {
            fail("relative temp outside of an array");
            return;
        }
        Opnd idx = var(d.rel, d.rel_comp);
        Opnd e = op2(Op::kAddU, idx, I(static_cast<int32_t>(d.index - lo)));
        Opnd ok = op2(Op::kCmpsU, e, cu(hi - lo), Cond::kLt);
        // Out of range writes go to the spare element
        Opnd e2 = sel(e, ok, cu(g->len));
        set_a0(op2(Op::kShlB, e2, I(2)));
        Opnd rv;
        rv.k = K::kRelV, rv.n = g->vreg, rv.off = (lo - g->first) * 4 + c;
        mov(rv, to_gpr(v));
    }

    bool setup();
    bool entry();
    bool body();
    bool alu(const S::Inst& in);
    bool component(const S::Inst& in, uint32_t c, Opnd d, bool sat);
    bool memory(const S::Inst& in);
    bool flow(const S::Inst& in, size_t& pc);
};

bool Lower::setup() {
    if (m_.stage != S::Stage::kCompute) return fail("ir3: only compute shaders");
    uint32_t slot = 0;
    for (const S::StorageBuf& b : m_.sbufs) {
        SbufBinding sb;
        sb.binding = b.binding, sb.writes = b.writes, sb.slot = slot++;
        oom_ |= !out_.sbufs.push(sb);
    }
    for (const S::Io& io : m_.inputs) {
        if (io.index != 0) return fail("ir3: input sets of lower_cs_sets() are not supported");
        if (io.sem == S::Sem::kNumGroups && out_.groups_slot == kNoSlot) out_.groups_slot = slot++;
        else if (io.sem != S::Sem::kNumGroups && io.sem != S::Sem::kLocalId && io.sem != S::Sem::kGroupId &&
                 io.sem != S::Sem::kGlobalId && io.sem != S::Sem::kLocalIndex)
            return fail("ir3: input not available to compute shaders");
    }
    for (const S::ConstBuf& c : m_.cbufs) {
        CbufRange r;
        r.binding = c.binding, r.vec4s = c.vec4s, r.slot = slot;
        slot += c.vec4s;
        oom_ |= !out_.cbufs.push(r);
    }
    out_.imm_slot = slot;
    if (!m_.outputs.empty()) return fail("ir3: compute shaders have no outputs");
    if (!m_.samplers.empty() || !m_.images.empty()) return fail("ir3: textures and images are not supported yet");
    for (uint32_t k = 0; k < 3; ++k) out_.local_size[k] = m_.local_size[k];
    if (!temp_v_.resize(size_t{m_.temps} * 4) || !in_v_.resize(m_.inputs.size() * 4)) return fail("ir3: out of memory");
    for (uint32_t& v : temp_v_) v = kNoV;
    for (uint32_t& v : in_v_) v = kNoV;
    // Overlapping arrays share one group
    for (const S::TempArray& a : m_.arrays) {
        uint32_t lo = a.first, hi = a.first + a.len;
        bool merged = true;
        while (merged) {
            merged = false;
            for (size_t i = 0; i < groups_.size(); ++i) {
                Group& g = groups_[i];
                if (g.first < hi && lo < g.first + g.len) {
                    lo = lo < g.first ? lo : g.first;
                    hi = hi > g.first + g.len ? hi : g.first + g.len;
                    groups_[i] = groups_.back();
                    groups_.pop();
                    merged = true;
                    break;
                }
            }
        }
        oom_ |= !groups_.push({lo, hi - lo, kNoV});
    }
    for (Group& g : groups_) {
        if (uint64_t{g.len + 1} * 4 > cg::kFullScalars) return fail("ir3: temp array too large for the register file");
        g.vreg = vnew(static_cast<uint16_t>((g.len + 1) * 4), 4, true);
    }
    return !oom_ || fail("ir3: out of memory");
}

bool Lower::entry() {
    bool lid = false;
    for (const S::Io& io : m_.inputs) lid |= io.sem == S::Sem::kLocalId || io.sem == S::Sem::kGlobalId || io.sem == S::Sem::kLocalIndex;
    if (lid) {
        for (uint32_t c = 0; c < 3; ++c) {
            lid_v_[c] = vnew();
            p_.vregs[lid_v_[c]].fixed = kLocalIdReg + c;
        }
        out_.prog.local_id_reg = kLocalIdReg;
    }
    for (uint32_t i = 0; i < m_.inputs.size(); ++i) {
        const S::Io& io = m_.inputs[i];
        if (io.sem == S::Sem::kGroupId || io.sem == S::Sem::kGlobalId) out_.prog.wg_id_const = kWorkGroupIdReg;
        if (io.sem == S::Sem::kGlobalId) {
            for (uint32_t c = 0; c < 3; ++c) {
                Opnd v = tmp();
                in_v_[i * 4 + c] = v.n;
                Opnd g = to_gpr(R(kWorkGroupIdReg + c));
                Opnd t = tmp();
                imul(t, g, I(static_cast<int32_t>(m_.local_size[c])));
                alu2(Op::kAddU, v, t, V(lid_v_[c]));
            }
        } else if (io.sem == S::Sem::kLocalIndex) {
            // local ids and sizes stay below 2^24
            Opnd v = tmp();
            in_v_[i * 4] = v.n;
            Opnd t = tmp();
            alu3(Op::kMadU24, t, I(static_cast<int32_t>(m_.local_size[1])), V(lid_v_[2]), V(lid_v_[1]));
            alu3(Op::kMadU24, v, I(static_cast<int32_t>(m_.local_size[0])), t, V(lid_v_[0]));
        }
    }
    p_.inits = static_cast<uint32_t>(p_.code.size());
    return !oom_ || fail("ir3: out of memory");
}

bool Lower::component(const S::Inst& in, uint32_t c, Opnd d, bool sat) {
    auto f = [&](uint32_t k) { return src(in.src[k], c, true); };
    auto u = [&](uint32_t k) { return src(in.src[k], c, false); };
    // cmps gives 1 or 0, IR booleans are ~0 or 0 (Mesa emits b2b32 the same way)
    auto bool_of = [&](Opnd cmp) {
        cmp.neg = true;
        alu1(Op::kAbsnegS, d, cmp);
    };
    auto fcmp = [&](Cond cond) { bool_of(op2(Op::kCmpsF, f(0), f(1), cond)); };
    auto icmp = [&](Op op, Cond cond) { bool_of(op2(op, u(0), u(1), cond)); };
    switch (in.op) {
    case S::Op::kMov:
        if (sat) alu2(Op::kMaxF, d, f(0), f(0), Cond::kLt, true);
        else mov(d, src_bits(in.src[0], c));
        return true;
    case S::Op::kSel: {
        Opnd cond = to_gpr(src_bits(in.src[0], c));
        sel_to(d, src_bits(in.src[1], c), cond, src_bits(in.src[2], c));
        if (sat) sat_fix(d);
        return true;
    }
    case S::Op::kAdd: alu2(Op::kAddF, d, f(0), f(1), Cond::kLt, sat); return true;
    case S::Op::kMul: alu2(Op::kMulF, d, f(0), f(1), Cond::kLt, sat); return true;
    case S::Op::kMin: alu2(Op::kMinF, d, f(0), f(1), Cond::kLt, sat); return true;
    case S::Op::kMax: alu2(Op::kMaxF, d, f(0), f(1), Cond::kLt, sat); return true;
    case S::Op::kMad: alu3(Op::kMadF32, d, f(0), f(1), f(2), sat); return true;
    case S::Op::kDiv: {
        Opnd r = tmp();
        sfu(Op::kRcp, r, f(1));
        alu2(Op::kMulF, d, f(0), r, Cond::kLt, sat);
        return true;
    }
    case S::Op::kRcp: case S::Op::kRsq: case S::Op::kSqrt: case S::Op::kExp2: case S::Op::kLog2:
    case S::Op::kSin: case S::Op::kCos: {
        const Op op = in.op == S::Op::kRcp ? Op::kRcp : in.op == S::Op::kRsq ? Op::kRsq : in.op == S::Op::kSqrt ? Op::kSqrt
                    : in.op == S::Op::kExp2 ? Op::kExp2 : in.op == S::Op::kLog2 ? Op::kLog2
                    : in.op == S::Op::kSin ? Op::kSin : Op::kCos;
        sfu(op, d, f(0));
        if (sat) sat_fix(d);
        return true;
    }
    case S::Op::kPow: {
        Opnd l = tmp(), e = tmp();
        sfu(Op::kLog2, l, f(0));
        alu2(Op::kMulF, e, l, f(1));
        sfu(Op::kExp2, d, e);
        if (sat) sat_fix(d);
        return true;
    }
    case S::Op::kFloor: alu1(Op::kFloorF, d, f(0), sat); return true;
    case S::Op::kCeil: alu1(Op::kCeilF, d, f(0), sat); return true;
    case S::Op::kTrunc: alu1(Op::kTruncF, d, f(0), sat); return true;
    case S::Op::kRound: alu1(Op::kRndneF, d, f(0), sat); return true;
    case S::Op::kFract: {
        Opnd x = f(0), fl = tmp();
        alu1(Op::kFloorF, fl, x);
        fl.neg = true;
        Opnd r = op2(Op::kAddF, x, fl);
        // x - floor(x) rounds to 1 for tiny negative x: the largest float below 1 instead
        Opnd lt = op2(Op::kCmpsF, r, cf(1.0f), Cond::kLt);
        sel_to(d, r, lt, cu(0x3f7fffffu));
        if (sat) sat_fix(d);
        return true;
    }
    case S::Op::kSign: {
        Opnd x = f(0);
        Opnd gt = op2(Op::kCmpsF, x, cf(0.0f), Cond::kGt);
        Opnd lt = op2(Op::kCmpsF, x, cf(0.0f), Cond::kLt);
        mov(d, op2(Op::kSubU, gt, lt), Type::kS32, Type::kF32);
        if (sat) sat_fix(d);
        return true;
    }
    case S::Op::kSlt: fcmp(Cond::kLt); return true;
    case S::Op::kSle: fcmp(Cond::kLe); return true;
    case S::Op::kSeq: fcmp(Cond::kEq); return true;
    case S::Op::kSne: fcmp(Cond::kNe); return true;
    case S::Op::kSge: fcmp(Cond::kGe); return true;
    case S::Op::kSgt: fcmp(Cond::kGt); return true;
    case S::Op::kIAdd: alu2(Op::kAddU, d, u(0), u(1)); return true;
    case S::Op::kISub: alu2(Op::kSubU, d, u(0), u(1)); return true;
    case S::Op::kIMul: imul(d, u(0), u(1)); return true;
    case S::Op::kINeg: {
        Opnd a = to_gpr(u(0));
        a.neg = true;
        alu1(Op::kAbsnegS, d, a);
        return true;
    }
    case S::Op::kIAbs: {
        Opnd a = to_gpr(u(0));
        a.abs = true;
        alu1(Op::kAbsnegS, d, a);
        return true;
    }
    case S::Op::kIMin: alu2(Op::kMinS, d, u(0), u(1)); return true;
    case S::Op::kIMax: alu2(Op::kMaxS, d, u(0), u(1)); return true;
    case S::Op::kUMin: alu2(Op::kMinU, d, u(0), u(1)); return true;
    case S::Op::kUMax: alu2(Op::kMaxU, d, u(0), u(1)); return true;
    case S::Op::kUDiv: udiv(d, Opnd{}, u(0), u(1)); return true;
    case S::Op::kUMod: udiv(Opnd{}, d, u(0), u(1)); return true;
    case S::Op::kIDiv: case S::Op::kIMod: {
        Opnd n = to_gpr(u(0)), dv = to_gpr(u(1));
        Opnd an = n, ad = dv;
        an.abs = ad.abs = true;
        Opnd na = tmp(), da = tmp(), r = tmp();
        alu1(Op::kAbsnegS, na, an);
        alu1(Op::kAbsnegS, da, ad);
        if (in.op == S::Op::kIDiv) udiv(r, Opnd{}, na, da);
        else udiv(Opnd{}, r, na, da);
        // quotient negative when the signs differ, remainder with the sign of the dividend
        Opnd sgn = in.op == S::Op::kIDiv ? op2(Op::kXorB, n, dv) : n;
        Opnd neg = op2(Op::kCmpsS, sgn, I(0), Cond::kLt);
        Opnd rn = r;
        rn.neg = true;
        Opnd nr = tmp();
        alu1(Op::kAbsnegS, nr, rn);
        sel_to(d, nr, neg, r);
        return true;
    }
    case S::Op::kShl: case S::Op::kIShr: case S::Op::kUShr: {
        Opnd b = u(1);
        b = b.k == K::kI ? I(b.imm & 31) : op2(Op::kAndB, b, I(31));
        const Op op = in.op == S::Op::kShl ? Op::kShlB : in.op == S::Op::kIShr ? Op::kAshrB : Op::kShrB;
        alu2(op, d, u(0), b);
        return true;
    }
    case S::Op::kAnd: alu2(Op::kAndB, d, u(0), u(1)); return true;
    case S::Op::kOr: alu2(Op::kOrB, d, u(0), u(1)); return true;
    case S::Op::kXor: alu2(Op::kXorB, d, u(0), u(1)); return true;
    case S::Op::kNot: alu1(Op::kNotB, d, u(0)); return true;
    case S::Op::kILt: icmp(Op::kCmpsS, Cond::kLt); return true;
    case S::Op::kIGe: icmp(Op::kCmpsS, Cond::kGe); return true;
    case S::Op::kIEq: icmp(Op::kCmpsU, Cond::kEq); return true;
    case S::Op::kINe: icmp(Op::kCmpsU, Cond::kNe); return true;
    case S::Op::kULt: icmp(Op::kCmpsU, Cond::kLt); return true;
    case S::Op::kUGe: icmp(Op::kCmpsU, Cond::kGe); return true;
    case S::Op::kI2F: case S::Op::kU2F:
        mov(d, to_gpr(u(0)), in.op == S::Op::kI2F ? Type::kS32 : Type::kU32, Type::kF32);
        if (sat) sat_fix(d);
        return true;
    case S::Op::kF2I: {
        // cov is used only inside [-2^31, 2^31): the ends saturate by compares
        Opnd x = to_gpr(u(0));
        Opnd t = cvt(x, Type::kF32, Type::kS32);
        Opnd hi = op2(Op::kCmpsF, x, cf(2147483648.0f), Cond::kGe);
        Opnd lo = op2(Op::kCmpsF, x, cf(-2147483648.0f), Cond::kLt);
        Opnd t1 = sel(cu(0x7fffffffu), hi, t);
        sel_to(d, cu(0x80000000u), lo, t1);
        return true;
    }
    case S::Op::kF2U: {
        Opnd x = to_gpr(u(0));
        Opnd t = cvt(x, Type::kF32, Type::kU32);
        Opnd pos = op2(Op::kCmpsF, x, cf(0.0f), Cond::kGt);
        Opnd hi = op2(Op::kCmpsF, x, cf(4294967296.0f), Cond::kGe);
        Opnd t1 = sel(t, pos, cu(0));
        sel_to(d, cu(0xffffffffu), hi, t1);
        return true;
    }
    default: return fail("ir3: unsupported operation");
    }
}

bool Lower::alu(const S::Inst& in) {
    const S::Dst& d = in.dst;
    if (d.file != S::File::kTemp) return fail("ir3: destination must be a temp");
    const S::OpClass cls = S::op_info(in.op).cls;
    const bool float_result = (cls == S::OpClass::kF && !(in.op >= S::Op::kSlt && in.op <= S::Op::kSgt)) || cls == S::OpClass::kAny;
    const bool sat = d.sat && float_result;
    const bool via = overlaps(in);
    Opnd res[4];
    for (uint32_t c = 0; c < 4; ++c)
        if (d.mask >> c & 1) res[c] = via ? tmp() : var(d.index, c);
    if (in.op == S::Op::kDp2 || in.op == S::Op::kDp3 || in.op == S::Op::kDp4) {
        const uint32_t n = in.op == S::Op::kDp2 ? 2 : in.op == S::Op::kDp3 ? 3 : 4;
        Opnd acc = tmp();
        alu2(Op::kMulF, acc, src(in.src[0], 0, true), src(in.src[1], 0, true));
        for (uint32_t k = 1; k < n; ++k) {
            Opnd t = tmp();
            alu3(Op::kMadF32, t, src(in.src[0], k, true), src(in.src[1], k, true), acc);
            acc = t;
        }
        for (uint32_t c = 0; c < 4; ++c)
            if (d.mask >> c & 1) {
                if (sat) alu2(Op::kMaxF, res[c], acc, acc, Cond::kLt, true);
                else mov(res[c], acc);
            }
    } else {
        for (uint32_t c = 0; c < 4; ++c)
            if ((d.mask >> c & 1) && !component(in, c, res[c], sat)) return false;
    }
    if (via)
        for (uint32_t c = 0; c < 4; ++c)
            if (d.mask >> c & 1) store_dst(d, c, res[c]);
    return !err;
}

bool Lower::memory(const S::Inst& in) {
    const bool shared = in.op == S::Op::kLdS || in.op == S::Op::kStS;
    const bool store = in.op == S::Op::kStG || in.op == S::Op::kStS;
    uint32_t slot = kNoSlot;
    if (!shared) {
        for (const SbufBinding& b : out_.sbufs)
            if (b.binding == in.unit) slot = b.slot;
        if (slot == kNoSlot) return fail("ir3: storage buffer not declared");
    }
    if (!store && in.dst.file != S::File::kTemp) return fail("ir3: destination must be a temp");
    const uint8_t mask = in.dst.mask; // stores: the components to store
    const bool via = !store && overlaps(in);
    Opnd res[4];
    for (uint32_t c = 0; c < 4; ++c)
        if (!store && (mask >> c & 1)) res[c] = via ? tmp() : var(in.dst.index, c);
    Opnd a = to_gpr(src(in.src[0], 0, false));
    // Dword index, or 2^30 for unaligned addresses: never below the dword count
    Opnd r = op2(Op::kShrB, a, I(2));
    Opnd m3 = op2(Op::kAndB, a, I(3));
    r = sel(cu(0x40000000u), m3, r);
    const uint32_t dwords = m_.shared_bytes >> 2;
    Opnd limit = shared ? (small_imm(static_cast<int32_t>(dwords)) ? I(static_cast<int32_t>(dwords)) : cu(dwords)) : C(slot * 4 + 2);
    Opnd base;
    const bool cbase = gen_ >= Gen::kA7xx && slot * 4 < kGprConstBase;
    if (!shared) {
        if (cbase) {
            base = C(slot * 4);
        } else {
            base = V(vnew(2, 2));
            mov(V(base.n, 0), C(slot * 4));
            mov(V(base.n, 1), C(slot * 4 + 1));
        }
    }
    for (uint32_t c = 0; c < 4; ++c) {
        if (!(mask >> c & 1)) continue;
        Opnd v;
        if (store) v = to_gpr(src(in.src[1], c, false));
        else mov(res[c], I(0));
        if (shared && !dwords) continue;
        Opnd q = c ? op2(Op::kAddU, r, I(static_cast<int32_t>(c))) : r;
        alu2(Op::kCmpsU, R(kRegP0), q, limit, Cond::kLt);
        const uint32_t skip = label();
        br(skip, true);
        VInst& mi = add(shared ? (store ? Op::kStl : Op::kLdl) : (store ? Op::kStg : Op::kLdg));
        mi.in.type = Type::kU32, mi.in.size = 1;
        if (shared) {
            mi.in.imm = static_cast<int32_t>(4 * c);
            mi.s[0] = a;
            if (store) mi.s[1] = v;
            else mi.d = res[c];
        } else {
            mi.s[0] = base;
            if (gen_ >= Gen::kA7xx) {
                mi.s[1] = a, mi.in.imm = static_cast<int32_t>(4 * c);
            } else {
                mi.s[1] = r, mi.in.imm = static_cast<int32_t>(c);
            }
            if (store) mi.s[2] = v;
            else mi.d = res[c];
        }
        bind(skip);
    }
    if (via)
        for (uint32_t c = 0; c < 4; ++c)
            if (mask >> c & 1) store_dst(in.dst, c, res[c]);
    return !err;
}

bool Lower::flow(const S::Inst& in, size_t& pc) {
    switch (in.op) {
    case S::Op::kIf: {
        Opnd cond = src(in.src[0], 0, false);
        // if (c) break; and if (c) continue; become one branch
        if (pc + 2 < m_.code.size() && m_.code[pc + 2].op == S::Op::kEndIf &&
            (m_.code[pc + 1].op == S::Op::kBreak || m_.code[pc + 1].op == S::Op::kCont)) {
            const Cf* l = nullptr;
            for (size_t i = cf_.size(); i-- > 0;)
                if (cf_[i].loop) {
                    l = &cf_[i];
                    break;
                }
            if (!l) return fail("ir3: break outside of a loop");
            alu2(Op::kCmpsU, R(kRegP0), cond, I(0), Cond::kNe);
            br(m_.code[pc + 1].op == S::Op::kBreak ? l->b : l->a, false);
            pc += 2;
            return true;
        }
        alu2(Op::kCmpsU, R(kRegP0), cond, I(0), Cond::kNe);
        Cf f{false, label(), label(), false};
        br(f.a, true);
        oom_ |= !cf_.push(f);
        return true;
    }
    case S::Op::kElse: {
        if (cf_.empty() || cf_.back().loop) return fail("ir3: else without if");
        Cf& f = cf_.back();
        jump(f.b);
        bind(f.a);
        f.has_else = true;
        return true;
    }
    case S::Op::kEndIf: {
        if (cf_.empty() || cf_.back().loop) return fail("ir3: endif without if");
        const Cf f = cf_.back();
        cf_.pop();
        bind(f.has_else ? f.b : f.a);
        return true;
    }
    case S::Op::kLoop: {
        Cf f{true, label(), label(), false};
        bind(f.a);
        oom_ |= !cf_.push(f);
        return true;
    }
    case S::Op::kEndLoop: {
        if (cf_.empty() || !cf_.back().loop) return fail("ir3: endloop without loop");
        const Cf f = cf_.back();
        cf_.pop();
        jump(f.a);
        bind(f.b);
        return true;
    }
    case S::Op::kBreak: case S::Op::kCont: {
        for (size_t i = cf_.size(); i-- > 0;)
            if (cf_[i].loop) {
                jump(in.op == S::Op::kBreak ? cf_[i].b : cf_[i].a);
                return true;
            }
        return fail("ir3: break outside of a loop");
    }
    case S::Op::kRet:
        if (end_label_ == kNoV) end_label_ = label();
        jump(end_label_);
        return true;
    case S::Op::kBarrier: case S::Op::kMemBar: {
        // Mesa emit_intrinsic_barrier(): fence for the memory, bar for the execution
        VInst& f = add(Op::kFence);
        f.in.rd = f.in.wr = true;
        f.in.g = f.in.l = !m_.sbufs.empty();
        if (in.op == S::Op::kBarrier) {
            VInst& b = add(Op::kBar);
            b.in.g = true, b.in.ss = b.in.sy = true;
            out_.barrier = true;
        }
        return true;
    }
    default: return fail("ir3: unsupported control flow");
    }
}

bool Lower::body() {
    for (size_t pc = 0; pc < m_.code.size() && !err; ++pc) {
        const S::Inst& in = m_.code[pc];
        const S::OpInfo& oi = S::op_info(in.op);
        if (S::is_double(in.op)) return fail("ir3: doubles are not supported yet, see lower_doubles()");
        switch (in.op) {
        case S::Op::kNop: break;
        case S::Op::kLdG: case S::Op::kStG: case S::Op::kLdS: case S::Op::kStS:
            if (!memory(in)) return false;
            break;
        case S::Op::kIf: case S::Op::kElse: case S::Op::kEndIf: case S::Op::kLoop: case S::Op::kEndLoop:
        case S::Op::kBreak: case S::Op::kCont: case S::Op::kRet: case S::Op::kBarrier: case S::Op::kMemBar:
            if (!flow(in, pc)) return false;
            break;
        default:
            if (oi.cls == S::OpClass::kTex || oi.cls == S::OpClass::kMem) return fail("ir3: texture, image and atomic operations are not supported yet");
            if (oi.cls == S::OpClass::kCtl) return fail("ir3: operation not available to compute shaders");
            if (in.op == S::Op::kDdx || in.op == S::Op::kDdy || S::is_interp(in.op)) return fail("ir3: operation not available to compute shaders");
            if (in.op == S::Op::kVoteAny) return fail("ir3: subgroup votes are not supported yet");
            if (!alu(in)) return false;
            break;
        }
        if (oom_) return fail("ir3: out of memory");
    }
    if (err) return false;
    if (!cf_.empty()) return fail("ir3: unterminated control flow");
    if (end_label_ != kNoV) bind(end_label_);
    VInst& e = add(Op::kEnd);
    e.kind = VInst::kEnd;
    return !oom_ || fail("ir3: out of memory");
}

bool Lower::run() { return setup() && entry() && body(); }

} // namespace

Limits default_limits(Gen gen) {
    Limits l;
    if (gen < Gen::kA7xx) l.reg_size_vec4 = 64, l.wave_granularity = 1;
    return l;
}

bool compile(const S::Module& m, Gen gen, Compiled& out, const char** err) { return compile(m, gen, default_limits(gen), out, err); }

bool compile(const S::Module& m, Gen gen, const Limits& lim, Compiled& out, const char** err) {
    out.words.clear(), out.cbufs.clear(), out.sbufs.clear(), out.imm.clear();
    out.prog = cs::Program{};
    out.instrs = out.const_vec4 = 0, out.groups_slot = kNoSlot, out.barrier = false;
    auto fail = [&](const char* e) {
        if (err) *err = e;
        out.words.clear();
        return false;
    };
    const char* e = nullptr;
    if (!S::validate(m, &e)) return fail(e ? e : "ir3: invalid module");
    if (m.shared_bytes > lim.shared_bytes || m.shared_bytes > cs::kMaxSharedBytes) return fail("ir3: too much shared memory");
    bool barrier = false;
    for (const S::Inst& in : m.code) barrier |= in.op == S::Op::kBarrier;
    // Mesa ir3_ra.c calc_cs_barrier_reg_budget(): the waves of a workgroup with a barrier share the register file
    const uint32_t n = m.local_size[0] * m.local_size[1] * m.local_size[2];
    const uint32_t gran = lim.wave_granularity ? lim.wave_granularity : 1;
    const uint32_t waves = (n + 64 * gran - 1) / (64 * gran) * gran;
    uint32_t max_scalars = cg::kFullScalars;
    if (barrier && m.stage == S::Stage::kCompute) {
        const uint32_t budget = lim.reg_size_vec4 / (waves / gran ? waves / gran : 1);
        if (!budget) return fail("ir3: out of registers for the waves of the workgroup");
        if (budget * 4 < max_scalars) max_scalars = budget * 4;
    }
    cg::Prog p;
    p.gen = gen;
    Lower lo(m, gen, p, out);
    uint32_t scalars = 0;
    if (!lo.run()) return fail(lo.err ? lo.err : "ir3: lowering failed");
    if (!cg::allocate(p, max_scalars, scalars, &e) || !cg::emit(p, out, &e)) return fail(e);
    const uint32_t consts = out.imm_slot * 4 + static_cast<uint32_t>(out.imm.size());
    out.const_vec4 = (consts + 3) / 4;
    out.prog.constlen = (out.const_vec4 + 3) & ~3u;
    if (out.prog.constlen > (gen >= Gen::kA7xx ? kMaxConstA7 : kMaxConstA6)) return fail("ir3: constants exceed the const file");
    out.prog.full_regs = scalars ? (scalars + 3) / 4 : 1;
    out.prog.half_regs = 0;
    out.prog.shared_bytes = m.shared_bytes;
    // Mesa ir3.c ir3_get_reg_independent_max_waves(): the branch stack is shared by the resident waves too
    if (out.barrier) {
        uint32_t max_waves = lim.max_waves;
        if (out.prog.branchstack) {
            const uint32_t bs = (out.prog.branchstack + 1) & ~1u;
            if (lim.branchstack_size / bs < max_waves) max_waves = lim.branchstack_size / bs;
        }
        if (waves > max_waves) return fail("ir3: workgroup with a barrier needs more resident waves than the branch stack allows");
    }
    return true;
}

bool fill_consts(const Compiled& c, const ConstInputs& in, gpu::Vec<uint32_t>& out) {
    if (!out.resize(size_t{c.const_vec4} * 4)) return false;
    for (uint32_t& w : out) w = 0;
    for (size_t i = 0; i < c.sbufs.size(); ++i) {
        uint32_t* d = out.data() + c.sbufs[i].slot * 4;
        const uint64_t dw = in.sbuf_bytes[i] / 4;
        d[0] = static_cast<uint32_t>(in.sbuf_iova[i]), d[1] = static_cast<uint32_t>(in.sbuf_iova[i] >> 32);
        d[2] = static_cast<uint32_t>(dw > (1u << 30) ? 1u << 30 : dw);
    }
    if (c.groups_slot != kNoSlot)
        for (uint32_t k = 0; k < 3; ++k) out[c.groups_slot * 4 + k] = in.groups[k];
    for (size_t i = 0; i < c.cbufs.size(); ++i) {
        const CbufRange& r = c.cbufs[i];
        const uint32_t n = in.cbuf_bytes[i] < r.vec4s * 16 ? in.cbuf_bytes[i] : r.vec4s * 16;
        uint8_t* d = reinterpret_cast<uint8_t*>(out.data() + r.slot * 4);
        for (uint32_t k = 0; k < n; ++k) d[k] = in.cbuf[i][k];
    }
    for (size_t i = 0; i < c.imm.size(); ++i) out[c.imm_slot * 4 + i] = c.imm[i];
    return true;
}

} // namespace fb::adreno::ir3
