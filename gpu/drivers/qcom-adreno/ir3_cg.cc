// Adreno a6xx/a7xx ir3 code generator for vertex, fragment and compute shaders: lowering of the shader IR
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

// Each IR component becomes a scalar virtual register. Operations the ISA lacks (integer division, the
// saturating float to integer conversions, bounds checked memory accesses) expand to sequences whose
// results do not depend on hardware behaviour outside of the documented ranges. Hardware inputs (vertex
// attributes, barycentrics, system values) are precoloured from r0 on; outputs are copied into vectors
// at the end whose allocated registers the program state names.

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
constexpr uint32_t kMaxConstGfx = 512;                   // vertex and fragment const files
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

// An output vector copied from the IR output components at the end
struct OutRef {
    enum Kind : uint8_t { kVarying, kPosition, kPointSize, kLayer, kViewport, kClip0, kClip1, kColor, kDepth, kSampleMask };
    Kind kind;
    uint8_t slot, mask, index;
    uint32_t vreg;
};

// Coordinate layout of an IR texture target (ir.h): coordinates, array layer and shadow reference
struct TexShape {
    uint8_t dims;
    bool array, shadow, cube, ms, buffer;
};
TexShape tex_shape(S::TexTarget t) {
    using T = S::TexTarget;
    switch (t) {
    case T::k1D: return {1, false, false, false, false, false};
    case T::k2D: case T::kRect: return {2, false, false, false, false, false};
    case T::k3D: return {3, false, false, false, false, false};
    case T::kCube: return {3, false, false, true, false, false};
    case T::k1DArray: return {1, true, false, false, false, false};
    case T::k2DArray: return {2, true, false, false, false, false};
    case T::kCubeArray: return {3, true, false, true, false, false};
    case T::kShadow1D: return {1, false, true, false, false, false};
    case T::kShadow2D: case T::kShadowRect: return {2, false, true, false, false, false};
    case T::kShadowCube: return {3, false, true, true, false, false};
    case T::kShadow2DArray: return {2, true, true, false, false, false};
    case T::kShadow1DArray: return {1, true, true, false, false, false};
    case T::kShadowCubeArray: return {3, true, true, true, false, false};
    case T::k2DMS: return {2, false, false, false, true, false};
    case T::k2DMSArray: return {2, true, false, false, true, false};
    case T::kBuffer: return {1, false, false, false, false, true};
    }
    return {2, false, false, false, false, false};
}

uint32_t top_bit(uint8_t mask) { return mask ? 32 - static_cast<uint32_t>(__builtin_clz(mask)) : 0; }

class Lower {
public:
    Lower(const S::Module& m, Gen gen, cg::Prog& p, Compiled& out) : m_(m), gen_(gen), p_(p), out_(out) {}
    bool run();
    void finish(); // after allocation: output registers into the program state
    bool oom() const { return oom_; }
    const char* err = nullptr;

private:
    const S::Module& m_;
    Gen gen_;
    cg::Prog& p_;
    Compiled& out_;
    gpu::Vec<uint32_t> temp_v_;   // IR temp component -> scalar vreg, kNoV until first use
    gpu::Vec<Group> groups_;
    gpu::Vec<Opnd> in_o_;         // IR input component -> its value, I(0) when none
    gpu::Vec<uint32_t> out_v_;    // IR output component -> scalar variable, kNoV until written
    gpu::Vec<OutRef> outs_;
    uint32_t lid_v_[3] = {kNoV, kNoV, kNoV};
    uint32_t ij_v_[6] = {kNoV, kNoV, kNoV, kNoV, kNoV, kNoV}; // prog::Fs ij_* order: persp/linear x pixel/centroid/sample
    gpu::Vec<uint32_t> loc_;       // fragment shader input -> first component location, kNoV for none
    uint32_t cursor_ = 0;          // next precoloured scalar
    bool interp_ops_ = false;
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
    Opnd ovar(uint32_t o, uint32_t c) {
        uint32_t& v = out_v_[o * 4 + c];
        if (v == kNoV) v = vnew(1, 1, true);
        return V(v);
    }
    Opnd dvar(const S::Dst& d, uint32_t c) { return d.file == S::File::kOutput ? ovar(d.index, c) : var(d.index, c); }
    static bool dst_ok(const S::Dst& d) {
        return d.file == S::File::kTemp || (d.file == S::File::kOutput && d.rel == S::kNoRel);
    }
    // A precoloured vector at the next scalars aligned to align
    uint32_t fixed(uint16_t width, uint32_t align = 1) {
        cursor_ = (cursor_ + align - 1) / align * align;
        const uint32_t v = vnew(width, 1);
        p_.vregs[v].fixed = cursor_;
        cursor_ += width;
        return v;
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
            const Opnd& o = in_o_[i * 4 + c];
            return o.k == K::kNone ? I(0) : o;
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
        case S::File::kOutput:
            if (s.rel != S::kNoRel) {
                fail("relative output read");
                return I(0);
            }
            o = ovar(s.index, sc);
            break;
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
            if (v.neg || v.abs) alu1(Op::kAbsnegF, dvar(d, c), v);
            else mov(dvar(d, c), v);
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
    bool entry_vs();
    bool entry_fs();
    bool body();
    bool outputs();
    bool texture(const S::Inst& in);
    bool kill(const S::Inst& in);
    uint32_t out_index(S::Sem sem, uint8_t index) const;
    bool tex_size(const S::Inst& in);
    Opnd vec(const Opnd* e, uint32_t n);
    uint32_t bary(uint32_t loc, uint32_t ij, bool ei);
    bool alu(const S::Inst& in);
    bool component(const S::Inst& in, uint32_t c, Opnd d, bool sat);
    bool memory(const S::Inst& in);
    bool flow(const S::Inst& in, size_t& pc);
};

bool fs_sysval(S::Sem s) {
    return s == S::Sem::kFragCoord || s == S::Sem::kFrontFace || s == S::Sem::kSampleId || s == S::Sem::kSampleMask;
}

bool Lower::setup() {
    const S::Stage st = m_.stage;
    if (st != S::Stage::kCompute && st != S::Stage::kVertex && st != S::Stage::kFragment)
        return fail("ir3: only vertex, fragment and compute shaders");
    uint32_t slot = 0;
    for (const S::StorageBuf& b : m_.sbufs) {
        SbufBinding sb;
        sb.binding = b.binding, sb.writes = b.writes, sb.slot = slot++;
        oom_ |= !out_.sbufs.push(sb);
    }
    for (const S::Io& io : m_.inputs) {
        if (st == S::Stage::kVertex) {
            if (io.sem != S::Sem::kGeneric && io.sem != S::Sem::kVertexId && io.sem != S::Sem::kInstanceId)
                return fail("ir3: input not available to vertex shaders");
            continue;
        }
        if (st == S::Stage::kFragment) {
            if (!fs_sysval(io.sem) && varying_slot(io.sem, io.index) == kNoVarying)
                return fail("ir3: fragment shader input not supported");
            if (io.sem == S::Sem::kPrimitiveId) return fail("ir3: gl_PrimitiveID in fragment shaders is not supported yet");
            if (io.sem == S::Sem::kFragCoord && io.mask & 2 && out_.coord_slot == kNoSlot) out_.coord_slot = slot++;
            continue;
        }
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
    for (const S::Io& io : m_.outputs) {
        const S::Sem s = io.sem;
        if (st == S::Stage::kCompute) return fail("ir3: compute shaders have no outputs");
        if (st == S::Stage::kVertex) {
            if (s != S::Sem::kPosition && s != S::Sem::kPointSize && varying_slot(s, io.index) == kNoVarying)
                return fail("ir3: vertex shader output not supported");
            if (s == S::Sem::kPrimitiveId || s == S::Sem::kPointCoord) return fail("ir3: not a vertex shader output");
        } else if (!((s == S::Sem::kColor && io.index < 8) || (s == S::Sem::kColor1 && io.index == 0) ||
                     (s == S::Sem::kDepth && io.index == 0) || (s == S::Sem::kSampleMask && io.index == 0))) {
            return fail("ir3: fragment shader output not supported");
        }
    }
    if (!m_.images.empty()) return fail("ir3: images are not supported yet");
    for (const S::Sampler& sm : m_.samplers) {
        // Immediate texture and sampler numbers (Mesa get_tex_samp_tex_src() without s2en)
        if (sm.unit > 15) return fail("ir3: sampler units above 15 are not supported");
        if (sm.unit + 1u > out_.prog.ntex) out_.prog.ntex = out_.prog.nsamp = sm.unit + 1u;
    }
    for (uint32_t k = 0; k < 3; ++k) out_.local_size[k] = m_.local_size[k];
    if (!temp_v_.resize(size_t{m_.temps} * 4) || !in_o_.resize(m_.inputs.size() * 4) ||
        !out_v_.resize(m_.outputs.size() * 4))
        return fail("ir3: out of memory");
    for (uint32_t& v : temp_v_) v = kNoV;
    for (Opnd& o : in_o_) o = Opnd{};
    for (uint32_t& v : out_v_) v = kNoV;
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
    if (m_.stage == S::Stage::kVertex) return entry_vs();
    if (m_.stage == S::Stage::kFragment) return entry_fs();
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
        if (io.sem == S::Sem::kGroupId || io.sem == S::Sem::kGlobalId) out_.prog.wg_id_reg = kWorkGroupIdReg;
        if (io.sem == S::Sem::kGlobalId) {
            for (uint32_t c = 0; c < 3; ++c) {
                Opnd v = tmp();
                in_o_[i * 4 + c] = v;
                Opnd g = to_gpr(R(kWorkGroupIdReg + c));
                Opnd t = tmp();
                imul(t, g, I(static_cast<int32_t>(m_.local_size[c])));
                alu2(Op::kAddU, v, t, V(lid_v_[c]));
            }
        } else if (io.sem == S::Sem::kLocalIndex) {
            // local ids and sizes stay below 2^24
            Opnd v = tmp();
            in_o_[i * 4] = v;
            Opnd t = tmp();
            alu3(Op::kMadU24, t, I(static_cast<int32_t>(m_.local_size[1])), V(lid_v_[2]), V(lid_v_[1]));
            alu3(Op::kMadU24, v, I(static_cast<int32_t>(m_.local_size[0])), t, V(lid_v_[0]));
        }
    }
    p_.inits = static_cast<uint32_t>(p_.code.size());
    return !oom_ || fail("ir3: out of memory");
}

// The VFD loads each attribute into consecutive registers, components outside its mask stay unwritten
bool Lower::entry_vs() {
    prog::Vs& vs = out_.vs;
    for (uint32_t i = 0; i < m_.inputs.size(); ++i) {
        const S::Io& io = m_.inputs[i];
        if (io.sem == S::Sem::kVertexId || io.sem == S::Sem::kInstanceId) {
            const uint32_t v = fixed(1);
            (io.sem == S::Sem::kVertexId ? vs.vertex_id : vs.instance_id) = static_cast<uint8_t>(p_.vregs[v].fixed);
            in_o_[i * 4] = V(v);
            continue;
        }
        const uint8_t mask = io.mask & 0xf;
        if (!mask) continue;
        const uint32_t n = top_bit(mask);
        const uint32_t v = fixed(static_cast<uint16_t>(n));
        vfd::Input a;
        a.location = io.index, a.regid = static_cast<uint8_t>(p_.vregs[v].fixed), a.mask = mask;
        oom_ |= !out_.attribs.push(a);
        for (uint32_t c = 0; c < n; ++c)
            if (mask >> c & 1) in_o_[i * 4 + c] = V(v, c);
    }
    p_.inits = static_cast<uint32_t>(p_.code.size());
    return !oom_ || fail("ir3: out of memory");
}

// bary.f of component location loc with the barycentrics in vector ij (Mesa create_frag_input())
uint32_t Lower::bary(uint32_t loc, uint32_t ij, bool ei) {
    const uint32_t d = vnew();
    VInst& b = add(Op::kBaryF);
    b.d = V(d), b.s[0] = I(static_cast<int32_t>(loc)), b.s[1] = V(ij), b.sn[1] = 2;
    b.in.ei = ei;
    return d;
}

uint32_t ij_index(const S::Io& io, bool per_sample) {
    const uint32_t at = per_sample || io.sample ? 2 : io.centroid ? 1 : 0;
    return 2 * at + (io.interp == S::Interp::kNoPerspective ? 1 : 0);
}

bool Lower::entry_fs() {
    prog::Fs& fs = out_.fs;
    const bool per_sample = S::per_sample(m_);
    fs.sample_shading = per_sample;
    for (const S::Inst& in : m_.code) {
        interp_ops_ |= S::is_interp(in.op);
        if (in.op == S::Op::kInterpS || in.op == S::Op::kInterpO)
            return fail("ir3: interpolation at a sample or offset is not supported yet");
    }
    // Half register system values first: half registers reach r0-r31 only
    for (uint32_t i = 0; i < m_.inputs.size(); ++i) {
        const S::Io& io = m_.inputs[i];
        if (io.sem != S::Sem::kFrontFace && io.sem != S::Sem::kSampleId) continue;
        const uint32_t v = fixed(1);
        Opnd h = V(v);
        h.half = true;
        Opnd t = tmp();
        if (io.sem == S::Sem::kFrontFace) {
            // 0 for front and -1 for back faces in a half register (Mesa load_front_face)
            fs.front_face = static_cast<uint8_t>(2 * p_.vregs[v].fixed);
            mov(t, h, Type::kS16, Type::kS32);
            Opnd b = tmp();
            alu1(Op::kNotB, b, t);
            in_o_[i * 4] = b;
        } else {
            fs.sample_id = static_cast<uint8_t>(2 * p_.vregs[v].fixed);
            mov(t, h, Type::kU16, Type::kU32);
            in_o_[i * 4] = t;
        }
    }
    for (uint32_t i = 0; i < m_.inputs.size(); ++i) {
        const S::Io& io = m_.inputs[i];
        if (io.sem == S::Sem::kSampleMask) {
            const uint32_t v = fixed(1);
            fs.sample_mask_in = static_cast<uint8_t>(p_.vregs[v].fixed);
            in_o_[i * 4] = V(v);
        } else if (io.sem == S::Sem::kFragCoord && (io.mask & 0xf)) {
            // x and y in 1/16 pixels as integers, z and 1/w as floats (Mesa get_frag_coord())
            const uint32_t v = fixed(4, 4);
            fs.frag_coord = static_cast<uint8_t>(p_.vregs[v].fixed);
            fs.coord_mask = io.mask & 0xf;
            for (uint32_t c = 0; c < 4; ++c) {
                if (!(io.mask >> c & 1)) continue;
                if (c >= 2) {
                    in_o_[i * 4 + c] = V(v, c);
                    continue;
                }
                Opnd t = tmp(), r = tmp();
                mov(t, V(v, c), Type::kU32, Type::kF32);
                alu2(Op::kMulF, r, t, cf(1.0f / 16.0f));
                if (c == 1) { // rows counted as the API wants: y * scale + offset
                    Opnd y = tmp();
                    alu3(Op::kMadF32, y, r, C(out_.coord_slot * 4), C(out_.coord_slot * 4 + 1));
                    r = y;
                }
                in_o_[i * 4 + c] = r;
            }
        }
    }
    // Component locations: each varying takes its components up to the highest one read
    uint32_t loc = 0;
    gpu::Vec<uint32_t>& locs = loc_;
    if (!locs.resize(m_.inputs.size())) return fail("ir3: out of memory");
    for (uint32_t i = 0; i < m_.inputs.size(); ++i) {
        const S::Io& io = m_.inputs[i];
        locs[i] = kNoV;
        if (fs_sysval(io.sem) || !(io.mask & 0xf)) continue;
        const uint32_t n = top_bit(io.mask & 0xf);
        prog::FsInput f;
        f.slot = varying_slot(io.sem, io.index), f.loc = static_cast<uint8_t>(loc), f.mask = static_cast<uint8_t>((1u << n) - 1);
        f.flat = io.interp == S::Interp::kFlat;
        f.point_coord = io.sem == S::Sem::kPointCoord;
        if (loc + n > prog::kMaxLocations) return fail("ir3: too many varying components");
        oom_ |= !out_.inputs.push(f);
        locs[i] = loc;
        loc += n;
        if (!f.flat) {
            const uint32_t k = ij_index(io, per_sample);
            if (ij_v_[k] == kNoV) ij_v_[k] = fixed(2, 2);
        }
    }
    out_.fs.total_in = loc;
    for (const S::Inst& in : m_.code)
        if (in.op == S::Op::kInterpC && in.src[0].file == S::File::kInput) {
            const S::Io& io = m_.inputs[in.src[0].index];
            if (io.interp == S::Interp::kFlat) continue;
            S::Io c = io;
            c.centroid = true;
            const uint32_t k = ij_index(c, per_sample);
            if (ij_v_[k] == kNoV) ij_v_[k] = fixed(2, 2);
        }
    uint8_t* const ijr[6] = {&fs.ij_persp_pixel, &fs.ij_linear_pixel, &fs.ij_persp_centroid,
                             &fs.ij_linear_centroid, &fs.ij_persp_sample, &fs.ij_linear_sample};
    for (uint32_t k = 0; k < 6; ++k)
        if (ij_v_[k] != kNoV) *ijr[k] = static_cast<uint8_t>(p_.vregs[ij_v_[k]].fixed);
    // Flat inputs first, so that (ei) can go on the last bary.f (Mesa ir3_legalize.c, QCTDD10204462_flat_ei)
    uint32_t nbary = 0, nflat = 0;
    for (uint32_t i = 0; i < m_.inputs.size(); ++i)
        if (locs[i] != kNoV) {
            const uint32_t n = top_bit(m_.inputs[i].mask & 0xf);
            for (uint32_t c = 0; c < n; ++c)
                if (m_.inputs[i].mask >> c & 1) ++(m_.inputs[i].interp == S::Interp::kFlat ? nflat : nbary);
        }
    const bool release = !interp_ops_;
    for (uint32_t i = 0; i < m_.inputs.size(); ++i) {
        const S::Io& io = m_.inputs[i];
        if (locs[i] == kNoV || io.interp != S::Interp::kFlat) continue;
        for (uint32_t c = 0; c < top_bit(io.mask & 0xf); ++c) {
            if (!(io.mask >> c & 1)) continue;
            const uint32_t d = vnew();
            VInst& f = add(Op::kFlatB);
            f.d = V(d), f.s[0] = I(static_cast<int32_t>(locs[i] + c)), f.s[1] = f.s[0];
            in_o_[i * 4 + c] = V(d);
        }
    }
    uint32_t left = nbary;
    for (uint32_t i = 0; i < m_.inputs.size(); ++i) {
        const S::Io& io = m_.inputs[i];
        if (locs[i] == kNoV || io.interp == S::Interp::kFlat) continue;
        const uint32_t ij = ij_v_[ij_index(io, per_sample)];
        for (uint32_t c = 0; c < top_bit(io.mask & 0xf); ++c)
            if (io.mask >> c & 1) in_o_[i * 4 + c] = V(bary(locs[i] + c, ij, release && --left == 0));
    }
    if (release && nflat && !nbary) {
        // (ei) on a bary.f to r63.x after flat inputs (Mesa ir3_legalize.c need_fake_bary_f)
        VInst& b = add(Op::kBaryF);
        b.d = R(63 * 4), b.s[0] = I(0), b.s[1] = R(0), b.sn[1] = 2;
        b.in.ei = true;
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
    case S::Op::kDdx: case S::Op::kDdy: {
        if (m_.stage != S::Stage::kFragment) return fail("ir3: derivatives outside of fragment shaders");
        // Fine derivatives: dsxpp.1 and dsxpp.1.p as one instruction (Mesa apply_fine_deriv_macro()),
        // into a register apart from the source
        const Op op = in.op == S::Op::kDdx ? Op::kDsxpp1 : Op::kDsypp1;
        Opnd a = to_gpr(f(0)), t = tmp();
        VInst& x = add(op);
        x.d = t, x.s[0] = a;
        VInst& y = add(op);
        y.d = t, y.s[0] = a, y.in.p = true, y.glue = true;
        if (sat) alu2(Op::kMaxF, d, t, t, Cond::kLt, true);
        else mov(d, t);
        out_.fs.pixlod = out_.fs.full_quad = true;
        return true;
    }
    case S::Op::kInterpC: {
        const S::Src& s = in.src[0];
        if (s.file != S::File::kInput || m_.stage != S::Stage::kFragment) return fail("ir3: interpolation of a non-input");
        const S::Io& io = m_.inputs[s.index];
        const uint32_t sc = S::swz_comp(s.swizzle, static_cast<uint8_t>(c));
        Opnd v;
        if (io.interp == S::Interp::kFlat || loc_[s.index] == kNoV || !(io.mask >> sc & 1)) {
            v = input(s.index, sc);
        } else {
            S::Io ce = io;
            ce.centroid = true;
            v = V(bary(loc_[s.index] + sc, ij_v_[ij_index(ce, out_.fs.sample_shading)], false));
        }
        v.abs = s.abs, v.neg = s.neg;
        if (sat) alu2(Op::kMaxF, d, v, v, Cond::kLt, true);
        else if (v.neg || v.abs) alu1(Op::kAbsnegF, d, v);
        else mov(d, v);
        return true;
    }
    default: return fail("ir3: unsupported operation");
    }
}

bool Lower::alu(const S::Inst& in) {
    const S::Dst& d = in.dst;
    if (!dst_ok(d)) return fail("ir3: destination must be a temp or an output");
    const S::OpClass cls = S::op_info(in.op).cls;
    const bool float_result = (cls == S::OpClass::kF && !(in.op >= S::Op::kSlt && in.op <= S::Op::kSgt)) || cls == S::OpClass::kAny;
    const bool sat = d.sat && float_result;
    const bool via = overlaps(in);
    Opnd res[4];
    for (uint32_t c = 0; c < 4; ++c)
        if (d.mask >> c & 1) res[c] = via ? tmp() : dvar(d, c);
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
    if (!store && !dst_ok(in.dst)) return fail("ir3: destination must be a temp or an output");
    const uint8_t mask = in.dst.mask; // stores: the components to store
    const bool via = !store && overlaps(in);
    Opnd res[4];
    for (uint32_t c = 0; c < 4; ++c)
        if (!store && (mask >> c & 1)) res[c] = via ? tmp() : dvar(in.dst, c);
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

// Consecutive registers holding e[0..n); float modifiers are applied
Opnd Lower::vec(const Opnd* e, uint32_t n) {
    const uint32_t w = vnew(static_cast<uint16_t>(n));
    for (uint32_t k = 0; k < n; ++k) {
        if (e[k].neg || e[k].abs) alu1(Op::kAbsnegF, V(w, k), e[k]);
        else mov(V(w, k), e[k]);
    }
    return V(w);
}

// Operand layout of Mesa emit_tex(): src1 = coordinates, 1D padding, shadow reference, array layer
// (+0.5 for float coordinates, ir3_nir_lower_array_sampler), txd gradients from component 4 on, sample
// index; src2 = texel offsets, then lod or bias. Projection is divided out (Mesa lowers all txp).
bool Lower::texture(const S::Inst& in) {
    if (in.op == S::Op::kTxs) return tex_size(in);
    const S::Sampler* sd = nullptr;
    for (const S::Sampler& sm : m_.samplers)
        if (sm.unit == in.unit) sd = &sm;
    if (!sd) return fail("ir3: sampler not declared");
    if (!dst_ok(in.dst)) return fail("ir3: destination must be a temp or an output");
    const bool fs = m_.stage == S::Stage::kFragment;
    const TexShape sh = tex_shape(in.target);
    const S::Op op = in.op;
    const bool fetch = op == S::Op::kTxf, lodq = op == S::Op::kLodq;
    if (lodq && !fs) return fail("ir3: LOD queries outside of fragment shaders");
    if ((sh.ms || sh.buffer) && !fetch) return fail("ir3: multisampled and buffer textures take only texel fetches");
    const bool cube_ref_s1 = in.target == S::TexTarget::kShadowCubeArray;
    const S::Src& s0 = in.src[0];
    auto fsrc = [&](const S::Src& s, uint32_t c) { return src(s, c, true); };
    auto isrc = [&](const S::Src& s, uint32_t c) { return src(s, c, false); };
    Opnd rq;
    if (op == S::Op::kTxp) {
        rq = tmp();
        sfu(Op::kRcp, rq, fsrc(s0, 3));
    }
    auto proj = [&](Opnd o) {
        if (op != S::Op::kTxp) return o;
        Opnd t = tmp();
        alu2(Op::kMulF, t, o, rq);
        return t;
    };
    Opnd e0[12], e1[6];
    uint32_t n0 = 0, n1 = 0;
    for (uint32_t k = 0; k < sh.dims; ++k) e0[n0++] = fetch ? isrc(s0, k) : proj(fsrc(s0, k));
    // 1D is 2D with a height of 1 (Mesa emit_tex())
    if (sh.dims == 1) e0[n0++] = fetch ? I(0) : cf(0.5f);
    const uint32_t layer_c = sh.dims, ref_c = sh.dims + (sh.array ? 1 : 0);
    if (sh.shadow && !lodq) {
        if (cube_ref_s1) e0[n0++] = fsrc(in.src[1], 1);
        else e0[n0++] = ref_c == 3 ? fsrc(s0, ref_c) : proj(fsrc(s0, ref_c));
    }
    if (sh.array && !lodq) {
        if (fetch) {
            e0[n0++] = isrc(s0, layer_c);
        } else {
            Opnd t = tmp();
            alu2(Op::kAddF, t, fsrc(s0, layer_c), cf(0.5f));
            e0[n0++] = t;
        }
    }
    if (op == S::Op::kTxd) {
        while (n0 < 4) e0[n0++] = I(0);
        for (uint32_t g = 1; g <= 2; ++g) {
            for (uint32_t k = 0; k < sh.dims; ++k) e0[n0++] = fsrc(in.src[g], k);
            if (sh.dims < 2) e0[n0++] = I(0);
        }
    }
    if (fetch && sh.ms) e0[n0++] = isrc(in.src[1], 0);
    const bool offs = S::has_tex_offset(in) && S::offset_axes(in.target) > 0;
    if (offs) {
        const uint32_t axes = S::offset_axes(in.target);
        for (uint32_t k = 0; k < axes; ++k) e1[n1++] = I(in.offset[k]);
        if (axes < 2) e1[n1++] = I(0);
    }
    Op hw;
    Type type = sd->ret == S::TexRet::kInt ? Type::kS32 : sd->ret == S::TexRet::kUint ? Type::kU32 : Type::kF32;
    switch (op) {
    case S::Op::kTex: case S::Op::kTxp:
        // Implicit derivatives exist in fragment shaders only (Mesa lower_invalid_implicit_lod: lod 0)
        hw = fs ? Op::kSam : Op::kSaml;
        if (!fs) e1[n1++] = I(0);
        break;
    case S::Op::kTxb:
        hw = fs ? Op::kSamb : Op::kSaml;
        e1[n1++] = fsrc(in.src[1], 0);
        break;
    case S::Op::kTxl: hw = Op::kSaml, e1[n1++] = fsrc(in.src[1], 0); break;
    case S::Op::kTxd: hw = Op::kSamgq; break;
    case S::Op::kTxf: {
        if (sh.ms) {
            hw = Op::kIsamm;
            break;
        }
        const S::Src& l = in.src[1];
        const bool lod0 = l.file == S::File::kImm && m_.imm[l.index * 4 + S::swz_comp(l.swizzle, 0)] == 0;
        hw = lod0 ? Op::kIsam : Op::kIsaml;
        if (!lod0) e1[n1++] = isrc(l, 0);
        break;
    }
    case S::Op::kTg4: {
        uint32_t comp = 0;
        if (!cube_ref_s1) {
            const S::Src& cs = in.src[1];
            if (cs.file != S::File::kImm) return fail("ir3: gather component must be an immediate");
            comp = m_.imm[cs.index * 4 + S::swz_comp(cs.swizzle, 0)];
            if (comp > 3) return fail("ir3: gather component out of range");
        }
        hw = static_cast<Op>(static_cast<uint32_t>(Op::kGather4r) + comp);
        break;
    }
    case S::Op::kLodq: hw = Op::kGetlod, type = Type::kS32; break;
    default: return fail("ir3: unsupported texture operation");
    }
    const Opnd a0 = vec(e0, n0);
    const Opnd a1 = n1 ? vec(e1, n1) : Opnd{};
    uint8_t wrmask = lodq ? 0x3 : static_cast<uint8_t>(in.dst.mask & 0xf);
    if (!wrmask) return true;
    const uint32_t dv = vnew(4);
    VInst& t = add(hw);
    t.in.type = type, t.in.wrmask = wrmask, t.in.samp = t.in.tex = in.unit;
    t.in.is3d = sh.dims == 3, t.in.a = sh.array && !lodq, t.in.o = offs;
    t.d = V(dv), t.dmask = wrmask;
    t.s[0] = a0, t.sn[0] = static_cast<uint8_t>(n0);
    if (n1) t.s[1] = a1, t.sn[1] = static_cast<uint8_t>(n1);
    for (uint32_t c = 0; c < 4; ++c) {
        if (!(in.dst.mask >> c & 1)) continue;
        if (!lodq) {
            store_dst(in.dst, c, V(dv, c));
        } else if (c < 2) {
            // 4.8 fixed point (Mesa emit_tex())
            Opnd f = cvt(V(dv, c), Type::kS32, Type::kF32), r = tmp();
            alu2(Op::kMulF, r, f, cf(1.0f / 256.0f));
            store_dst(in.dst, c, r);
        } else {
            store_dst(in.dst, c, I(0));
        }
    }
    return !oom_ || fail("ir3: out of memory");
}

// getsize gives the minified size and the array layers in w, getinfo the levels in z (Mesa emit_tex_txs(),
// emit_tex_info()); texel buffers take getbuf
bool Lower::tex_size(const S::Inst& in) {
    if (!dst_ok(in.dst)) return fail("ir3: destination must be a temp or an output");
    const TexShape sh = tex_shape(in.target);
    const uint8_t m = in.dst.mask & 0xf;
    if (!m) return true;
    const uint32_t gs = vnew(4);
    const Opnd lod = sh.buffer ? Opnd{} : to_gpr(src(in.src[0], 0, false));
    VInst& g = add(sh.buffer ? Op::kGetbuf : Op::kGetsize);
    g.in.type = Type::kU32, g.in.wrmask = 0xf, g.in.tex = in.unit;
    if (!sh.buffer) g.in.is3d = sh.dims == 3, g.in.a = sh.array, g.s[0] = lod;
    g.d = V(gs), g.dmask = 0xf;
    Opnd levels = I(1);
    if ((m & 8) && !sh.buffer) {
        const uint32_t gi = vnew(4);
        VInst& i = add(Op::kGetinfo);
        i.in.type = Type::kU32, i.in.wrmask = 0x4, i.in.tex = in.unit;
        i.d = V(gi), i.dmask = 0x4;
        levels = V(gi, 2);
    }
    const bool y = sh.dims >= 2 || sh.cube;
    Opnd r[4] = {V(gs, 0), y ? V(gs, 1) : I(0), I(0), levels};
    if (in.target == S::TexTarget::k1DArray || in.target == S::TexTarget::kShadow1DArray) r[1] = V(gs, 3);
    else if (in.target == S::TexTarget::k3D) r[2] = V(gs, 2);
    else if (sh.array) r[2] = V(gs, 3);
    if (sh.buffer) r[1] = I(0);
    for (uint32_t c = 0; c < 4; ++c)
        if (m >> c & 1) store_dst(in.dst, c, r[c]);
    return !oom_ || fail("ir3: out of memory");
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
        case S::Op::kKill:
            if (!kill(in)) return false;
            break;
        default:
            if (oi.cls == S::OpClass::kTex) {
                if (!texture(in)) return false;
                break;
            }
            if (oi.cls == S::OpClass::kMem) return fail("ir3: image and atomic operations are not supported yet");
            if (oi.cls == S::OpClass::kCtl) return fail("ir3: operation not supported in this stage");
            if ((in.op == S::Op::kDdx || in.op == S::Op::kDdy || S::is_interp(in.op)) && m_.stage != S::Stage::kFragment)
                return fail("ir3: operation only available to fragment shaders");
            if (in.op == S::Op::kVoteAny) return fail("ir3: subgroup votes are not supported yet");
            if (!alu(in)) return false;
            break;
        }
        if (oom_) return fail("ir3: out of memory");
    }
    if (err) return false;
    if (!cf_.empty()) return fail("ir3: unterminated control flow");
    if (end_label_ != kNoV) bind(end_label_);
    if (!outputs()) return false;
    VInst& e = add(Op::kEnd);
    e.kind = VInst::kEnd;
    return !oom_ || fail("ir3: out of memory");
}

// kill does not end the fiber in every case: inside loops the killed fibers branch to the end
// (Mesa ir3_legalize.c kill_sched())
bool Lower::kill(const S::Inst& in) {
    if (m_.stage != S::Stage::kFragment) return fail("ir3: discard outside of fragment shaders");
    if (in.src[0].file == S::File::kNone) alu2(Op::kCmpsU, R(kRegP0), I(0), cu(0), Cond::kEq);
    else alu2(Op::kCmpsU, R(kRegP0), src_bits(in.src[0], 0), I(0), Cond::kNe);
    VInst& k = add(Op::kKill);
    k.s[0] = R(kRegP0);
    out_.kills = true;
    bool loop = false;
    for (const Cf& f : cf_) loop |= f.loop;
    if (loop) {
        if (end_label_ == kNoV) end_label_ = label();
        br(end_label_, false);
    }
    return !oom_ || fail("ir3: out of memory");
}

uint32_t Lower::out_index(S::Sem sem, uint8_t index) const {
    for (uint32_t o = 0; o < m_.outputs.size(); ++o)
        if (m_.outputs[o].sem == sem && m_.outputs[o].index == index) return o;
    return kNoV;
}

// Copies the IR outputs into the vectors the program state names; unwritten components are 0
bool Lower::outputs() {
    if (m_.stage == S::Stage::kCompute) return true;
    auto comp = [&](uint32_t o, uint32_t c) {
        const uint32_t v = o == kNoV ? kNoV : out_v_[o * 4 + c];
        return v == kNoV ? I(0) : V(v);
    };
    auto make = [&](OutRef::Kind k, uint8_t slot, uint8_t mask, uint8_t index, uint16_t width, auto&& value) {
        const uint32_t v = vnew(width);
        for (uint32_t c = 0; c < width; ++c) mov(V(v, c), value(c));
        oom_ |= !outs_.push({k, slot, mask, index, v});
    };
    if (m_.stage == S::Stage::kVertex) {
        uint32_t nclip = 0, ncull = 0;
        for (const S::Io& io : m_.outputs) {
            const uint32_t n = 4 * io.index + top_bit(io.mask & 0xf);
            if (io.sem == S::Sem::kClipDist && n > nclip) nclip = n;
            if (io.sem == S::Sem::kCullDist && n > ncull) ncull = n;
        }
        if (nclip + ncull > 8) return fail("ir3: more than 8 clip and cull distances");
        for (uint32_t o = 0; o < m_.outputs.size(); ++o) {
            const S::Io& io = m_.outputs[o];
            auto one = [&](uint32_t c) { return comp(o, c); };
            if (io.sem == S::Sem::kPosition) make(OutRef::kPosition, 0, 0xf, 0, 4, one);
            else if (io.sem == S::Sem::kPointSize) make(OutRef::kPointSize, 0, 1, 0, 1, one);
            else if (io.sem == S::Sem::kLayer) make(OutRef::kLayer, 0, 1, 0, 1, one);
            else if (io.sem == S::Sem::kViewport) make(OutRef::kViewport, 0, 1, 0, 1, one);
            const uint8_t slot = varying_slot(io.sem, io.index);
            if (slot != kNoVarying) make(OutRef::kVarying, slot, io.mask & 0xf, 0, 4, one);
        }
        // Clip distances first, cull distances after them (Mesa ir3 clip/cull packing into CLIP_DIST0/1)
        auto dist = [&](uint32_t k) {
            if (k < nclip) return comp(out_index(S::Sem::kClipDist, static_cast<uint8_t>(k / 4)), k % 4);
            k -= nclip;
            return comp(out_index(S::Sem::kCullDist, static_cast<uint8_t>(k / 4)), k % 4);
        };
        if (nclip + ncull) make(OutRef::kClip0, 0, 0xf, 0, 4, [&](uint32_t c) { return dist(c); });
        if (nclip + ncull > 4) make(OutRef::kClip1, 0, 0xf, 0, 4, [&](uint32_t c) { return dist(4 + c); });
        out_.vs.clip_mask = static_cast<uint8_t>((1u << nclip) - 1);
        out_.vs.cull_mask = static_cast<uint8_t>(((1u << ncull) - 1) << nclip);
    } else {
        for (uint32_t o = 0; o < m_.outputs.size(); ++o) {
            const S::Io& io = m_.outputs[o];
            auto one = [&](uint32_t c) { return comp(o, c); };
            switch (io.sem) {
            case S::Sem::kColor: make(OutRef::kColor, 0, 0xf, io.index, 4, one); break;
            case S::Sem::kColor1:
                // The second source of dual source blending is the output of target 1
                if (out_index(S::Sem::kColor, 1) != kNoV) return fail("ir3: second colour source and render target 1 both written");
                make(OutRef::kColor, 0, 0xf, 1, 4, one);
                out_.fs.dual_src = true;
                break;
            case S::Sem::kDepth: make(OutRef::kDepth, 0, 1, 0, 1, one); break;
            default: make(OutRef::kSampleMask, 0, 1, 0, 1, one); break;
            }
        }
    }
    for (const OutRef& r : outs_) {
        VInst& k = add(Op::kNop);
        k.kind = VInst::kKeep, k.s[0] = V(r.vreg);
    }
    return !oom_ || fail("ir3: out of memory");
}

void Lower::finish() {
    prog::Vs& vs = out_.vs;
    prog::Fs& fs = out_.fs;
    for (const OutRef& r : outs_) {
        const uint8_t reg = static_cast<uint8_t>(p_.vregs[r.vreg].phys);
        switch (r.kind) {
        case OutRef::kVarying: oom_ |= !out_.outputs.push({r.slot, reg, r.mask}); break;
        case OutRef::kPosition: vs.position = reg; break;
        case OutRef::kPointSize: vs.point_size = reg; break;
        case OutRef::kLayer: vs.layer = reg; break;
        case OutRef::kViewport: vs.viewport = reg; break;
        case OutRef::kClip0: vs.clip0 = reg; break;
        case OutRef::kClip1: vs.clip1 = reg; break;
        case OutRef::kColor: fs.color[r.index] = reg; break;
        case OutRef::kDepth: fs.depth = reg; break;
        case OutRef::kSampleMask: fs.sample_mask = reg; break;
        }
    }
    // gl_FragColor goes to every render target
    if (m_.color0_all && m_.stage == S::Stage::kFragment)
        for (uint32_t i = 1; i < 8; ++i) fs.color[i] = fs.color[0];
}

bool Lower::run() { return setup() && entry() && body(); }

} // namespace

Limits default_limits(Gen gen) {
    Limits l;
    if (gen < Gen::kA7xx) l.reg_size_vec4 = 64, l.wave_granularity = 1;
    return l;
}

bool compile(const S::Module& m, Gen gen, Compiled& out, const char** err) { return compile(m, gen, default_limits(gen), out, err); }

uint8_t varying_slot(S::Sem sem, uint8_t index) {
    switch (sem) {
    case S::Sem::kGeneric: return index < 128 ? index : kNoVarying;
    case S::Sem::kColor: return index < 2 ? static_cast<uint8_t>(128 + index) : kNoVarying;
    case S::Sem::kBackColor: return index < 2 ? static_cast<uint8_t>(130 + index) : kNoVarying;
    case S::Sem::kTexCoord: return index < 8 ? static_cast<uint8_t>(132 + index) : kNoVarying;
    case S::Sem::kFog: return index == 0 ? 140 : kNoVarying;
    case S::Sem::kClipDist: return index < 2 ? static_cast<uint8_t>(141 + index) : kNoVarying;
    case S::Sem::kCullDist: return index < 2 ? static_cast<uint8_t>(143 + index) : kNoVarying;
    case S::Sem::kPointCoord: return index == 0 ? 145 : kNoVarying;
    case S::Sem::kLayer: return index == 0 ? 146 : kNoVarying;
    case S::Sem::kViewport: return index == 0 ? 147 : kNoVarying;
    case S::Sem::kPrimitiveId: return index == 0 ? 148 : kNoVarying;
    default: return kNoVarying;
    }
}

prog::Vs vs_program(const Compiled& c) {
    prog::Vs v = c.vs;
    v.prog = c.prog;
    v.outputs = c.outputs.data(), v.noutputs = static_cast<uint32_t>(c.outputs.size());
    return v;
}

prog::Fs fs_program(const Compiled& c) {
    prog::Fs f = c.fs;
    f.prog = c.prog;
    f.inputs = c.inputs.data(), f.ninputs = static_cast<uint32_t>(c.inputs.size());
    return f;
}

bool compile(const S::Module& m, Gen gen, const Limits& lim, Compiled& out, const char** err) {
    out.words.clear(), out.cbufs.clear(), out.sbufs.clear(), out.imm.clear();
    out.attribs.clear(), out.outputs.clear(), out.inputs.clear();
    out.prog = cs::Program{};
    out.vs = prog::Vs{}, out.fs = prog::Fs{};
    out.instrs = out.const_vec4 = 0, out.groups_slot = out.coord_slot = kNoSlot, out.barrier = out.kills = false;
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
    lo.finish();
    if (lo.oom()) return fail("ir3: out of memory");
    const uint32_t consts = out.imm_slot * 4 + static_cast<uint32_t>(out.imm.size());
    out.const_vec4 = (consts + 3) / 4;
    out.prog.constlen = (out.const_vec4 + 3) & ~3u;
    const bool compute = m.stage == S::Stage::kCompute;
    // Mesa ir3_compiler.c: max_const_compute, max_const_geom and max_const_frag
    const uint32_t max_const = !compute ? kMaxConstGfx : gen >= Gen::kA7xx ? kMaxConstA7 : kMaxConstA6;
    if (out.prog.constlen > max_const) return fail("ir3: constants exceed the const file");
    // Mesa ir3_compiler_nir.c: at least 8 vec4 for vertex shaders, 4 for fragment shaders (QCTDD08517960)
    const uint32_t min_const = m.stage == S::Stage::kVertex ? 8 : m.stage == S::Stage::kFragment ? 4 : 0;
    if (out.prog.constlen < min_const) out.prog.constlen = min_const;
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
    if (c.coord_slot != kNoSlot)
        out[c.coord_slot * 4] = fbits(in.coord_scale), out[c.coord_slot * 4 + 1] = fbits(in.coord_offset);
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
