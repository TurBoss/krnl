// Tegra fragment processor compiler: krnl shader IR to the internal IR, control flow flattened
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/nvidia-tegra/fp/gfp.h"

#include "core/pipe.h"
#include "core/shader/fmath.h"

// The fragment unit has no branches: the IR is executed symbolically, every register component holds an
// expression. If/Else become selects at EndIf, loops unroll until their exit is known, discards AND the
// conditions of their path. The lowerings follow the grate driver's NIR passes (gfp_nir.c and the Mesa
// passes it runs): blending, colour mask and logic op on a destination read, texture wraps, depth
// compare, D16 reads, gl_FragDepth, gl_FragCoord, derivatives, point smoothing and user clip planes.
namespace fb::tegra::fp::gfp {

namespace {

namespace sh = gpu::shader;
namespace fm = gpu::fmath;
using sh::Op;

constexpr float kPi = 3.14159265358979323846f;
constexpr uint32_t kMaxUnroll = 32;        // as the grate NIR options (max_unroll_iterations)
constexpr uint32_t kMaxSelectChain = 64;   // elements of a relatively addressed array
constexpr uint32_t kMaxInstrs = 1u << 16;  // translated instructions before giving up

// Kind of a non-constant value; constants carry a hint from the op that made them
enum class Ty : uint8_t { kF, kI, kU, kB, kAny };
// kBad: a merge of differently typed values (a register reused), an error only when read
enum class Kind : uint8_t { kConst, kUni, kVal, kBad };

// A plain read of a varying, interpolated at each use by the per-use passes
struct IplRef {
    uint32_t semantic = 0;
    uint8_t comp = 0;
    bool flat = false, valid = false;
};

// x == c or x != c with a constant c, for dropping exclusive guards of discards
struct Cmp {
    uint8_t op = 0; // 0 none, 1 eq, 2 ne
    uint64_t x = 0;
    float c = 0.0f;
};

struct SVal {
    Kind kind = Kind::kConst;
    Ty ty = Ty::kAny;
    uint32_t bits = 0; // kConst: the IR word, kUni: dword of constant buffer 0
    Src src;           // kVal without ref
    IplRef ref;
    Cmp cmp;
};

bool mismatch(const SVal& a, const SVal& b) {
    bool ia = a.ty == Ty::kI || a.ty == Ty::kU, ib = b.ty == Ty::kI || b.ty == Ty::kU;
    return a.kind == Kind::kVal && b.kind == Kind::kVal && a.ty != b.ty && !(ia && ib);
}

SVal cst(uint32_t bits, Ty hint) {
    SVal v;
    v.bits = bits, v.ty = hint;
    return v;
}
SVal cstf(float f) { return cst(fm::bits(f), Ty::kF); }
SVal cstb(bool b) { return cst(b ? ~0u : 0u, Ty::kB); }
SVal sval(Src s, Ty ty) {
    SVal v;
    v.kind = Kind::kVal, v.ty = ty, v.src = s;
    return v;
}
float as_f(const SVal& v) { return fm::from_bits(v.bits); }
bool is_c(const SVal& v) { return v.kind == Kind::kConst; }

// constant interpreted as a type hint asks
float const_value(const SVal& v, Ty want) {
    Ty t = want == Ty::kAny ? v.ty : want;
    switch (t) {
    case Ty::kI: return float(int32_t(v.bits));
    case Ty::kU: return float(v.bits);
    case Ty::kB: return v.bits ? 1.0f : 0.0f;
    case Ty::kF: return as_f(v);
    default:
        // unknown: small integers are integers, ~0 a boolean, the rest floats
        if (v.bits == ~0u) return 1.0f;
        if (v.bits < 0x01000000u) return float(v.bits);
        return as_f(v);
    }
}

struct CseKey {
    uint8_t op, cc, sat, n, prec;
    uint8_t kind[2 * kMaxTerms], mods[2 * kMaxTerms];
    uint64_t id[2 * kMaxTerms];
    bool operator==(const CseKey& o) const {
        if (op != o.op || cc != o.cc || sat != o.sat || n != o.n || prec != o.prec) return false;
        for (uint32_t i = 0; i < 2u * n; ++i)
            if (kind[i] != o.kind[i] || mods[i] != o.mods[i] || id[i] != o.id[i]) return false;
        return true;
    }
};
struct CseEntry {
    CseKey key;
    Value* dst;
};

struct IplEntry {
    uint64_t key;
    Instr* instr;
};

struct Undo {
    uint32_t slot;
    SVal old;
};

struct IfFrame {
    bool is_static; // constant condition: one branch translated
    SVal cond;
    uint32_t then_start, else_start, snap_start;
    uint32_t then_serial, else_serial;
    bool in_else;
};

// running: lanes in the loop, active: those running this iteration (not continued); both relative to the lanes
// that entered, so an unconditional break folds them to false
struct LoopFrame {
    uint32_t start, iter, base; // base: dynamic ifs open at the loop
    SVal running, active;
    bool left, cont; // values captured in loop_left / loop_cont
};

struct Front {
    Ctx& ctx;
    const sh::Module& m;
    const Key& key;

    uint32_t out_base = 0, ctl_base = 0, nslots = 0;
    Vec<SVal> regs;
    Vec<uint8_t> written; // outputs

    Vec<Undo> undo;
    Vec<SVal> snap;
    Vec<uint32_t> logged;
    uint32_t serial = 0;
    Vec<IfFrame> ifs;
    Vec<LoopFrame> loops;
    Vec<SVal> loop_left, loop_cont, ret_left; // per loop level ctl_base slots, outputs
    bool ret_valid = false;
    SVal fn_running = cstb(true); // lanes not returned
    Vec<SVal> path; // conditions of the dynamic ifs around

    Vec<uint32_t> match; // If: its Else or EndIf, Else: its EndIf, Loop: its EndLoop

    Vec<IplEntry> ipls;
    Vec<CseEntry> cse;
    Vec<uint32_t> cse_hash;

    SVal face; // front facing, computed once
    bool have_face = false;

    Front(Ctx& c, const sh::Module& mod) : ctx(c), m(mod), key(*c.key) {}

    bool fail(const char* msg) { return error(ctx, msg); }

    // constants 0, +-1, +-2 are free operands, others are placed by the scheduler
    Src gconst(float f) {
        Src s;
        float a = f < 0.0f ? -f : f;
        if (f == 0.0f || fm::isnan(f)) return src_special(SrcKind::kZero);
        if (a == 1.0f || a == 2.0f) {
            s.kind = SrcKind::kOne, s.neg = f < 0.0f, s.x2 = a == 2.0f;
            return s;
        }
        s.kind = SrcKind::kImm, s.imm = f;
        return s;
    }

    // fp20 constant of a type, the driver fills it from the uniforms or its state
    Src driver_const(ConstType type, uint32_t offset) {
        Src s;
        s.kind = SrcKind::kConst;
        for (uint32_t i = 0; i < ctx.vconsts.size(); ++i) {
            const Const& c = ctx.vconsts[i].h[0];
            if (c.type == type && c.offset == offset && !c.fx10) {
                s.const_reg = i;
                return s;
            }
        }
        VConst c{};
        c.h[0].type = type, c.h[0].offset = offset;
        if (!ctx.vconsts.push(c)) fail(kMemoryMsg);
        s.const_reg = uint32_t(ctx.vconsts.size() - 1);
        return s;
    }

    // logical identity of a source: per use interpolations of one varying are the same
    static uint64_t src_id(const Src& s) {
        switch (s.kind) {
        case SrcKind::kValue:
        case SrcKind::kQuad: {
            const Value* v = s.value;
            uint64_t q = s.kind == SrcKind::kQuad ? uint64_t(s.const_reg) << 56 : 0;
            if (v->def && v->def->type == InstrType::kIpl) {
                const Instr* d = v->def;
                return q | 1ull << 62 | uint64_t(d->ipl.semantic) << 16 | d->ipl.component[0] << 4 | d->ipl.flat << 3 |
                       (d->ipl.dst[1] == v) << 2 | v->prec;
            }
            return q | 2ull << 62 | v->index;
        }
        case SrcKind::kConst: return uint64_t(s.const_reg) << 2 | s.const_half << 1 | s.const_fx10;
        case SrcKind::kImm: return fm::bits(s.imm);
        default: return 0;
        }
    }
    static uint8_t src_mods(const Src& s) { return uint8_t(s.neg | s.abs << 1 | s.x2 << 2); }

    static uint32_t hash(const CseKey& k) {
        uint64_t h = k.op | k.cc << 4 | k.sat << 6 | uint64_t(k.n) << 8 | uint64_t(k.prec) << 12;
        for (uint32_t i = 0; i < 2u * k.n; ++i) h = (h ^ k.id[i] ^ uint64_t(k.kind[i]) << 48 ^ uint64_t(k.mods[i]) << 52) * 0x100000001b3ull;
        return uint32_t(h ^ h >> 32);
    }

    bool cse_grow() {
        uint32_t size = cse_hash.size() ? uint32_t(cse_hash.size()) * 2 : 256;
        Vec<uint32_t> t;
        if (!t.resize(size)) return fail(kMemoryMsg);
        for (uint32_t i = 0; i < size; ++i) t[i] = ~0u;
        for (uint32_t e = 0; e < cse.size(); ++e) {
            uint32_t h = hash(cse[e].key) & (size - 1);
            while (t[h] != ~0u) h = (h + 1) & (size - 1);
            t[h] = e;
        }
        cse_hash = static_cast<Vec<uint32_t>&&>(t);
        return true;
    }

    // ALU instruction shared by equal computations (the NIR CSE before the grate translation)
    Src alu_c(AluOp op, Cc cc, bool sat, uint32_t n, const Term* terms, Prec prec = kFp20) {
        CseKey k{};
        k.op = op, k.cc = cc, k.sat = sat, k.n = uint8_t(n), k.prec = prec;
        for (uint32_t t = 0; t < n; ++t) {
            const Src* s[2] = {&terms[t].a, &terms[t].b};
            for (uint32_t i = 0; i < 2; ++i) {
                k.kind[2 * t + i] = uint8_t(s[i]->kind);
                k.mods[2 * t + i] = src_mods(*s[i]);
                k.id[2 * t + i] = src_id(*s[i]);
            }
        }
        if (cse.size() * 2 >= cse_hash.size() && !cse_grow()) return src_special(SrcKind::kZero);
        uint32_t mask = uint32_t(cse_hash.size()) - 1, h = hash(k) & mask;
        for (; cse_hash[h] != ~0u; h = (h + 1) & mask)
            if (cse[cse_hash[h]].key == k) return src_value(cse[cse_hash[h]].dst);
        Value* dst = alu(ctx, op, cc, sat, n, terms, prec)->alu.dst;
        cse_hash[h] = uint32_t(cse.size());
        if (!cse.push({k, dst})) fail(kMemoryMsg);
        return src_value(dst);
    }
    Src alu2_c(AluOp op, Cc cc, bool sat, Term t0, Term t1) {
        Term t[2] = {t0, t1};
        return alu_c(op, cc, sat, 2, t);
    }

    static Src one() { return src_special(SrcKind::kOne); }
    static Src zero() { return src_special(SrcKind::kZero); }

    // fresh: a new interpolation, not the cached one (lookups read coordinates in place)
    Src input_ipl(uint32_t semantic, uint32_t comp, bool flat, bool fresh) {
        sh::Sem sem = semantic_sem(semantic);
        bool lowp = (sem == sh::Sem::kColor || sem == sh::Sem::kBackColor) && key.clamped_colors;
        uint32_t key_comp = lowp ? comp & ~1u : comp;
        uint64_t k = uint64_t(semantic) << 8 | key_comp << 1 | flat;
        Instr* instr = nullptr;
        if (!ctx.ipl_per_use && !fresh)
            for (uint32_t i = 0; i < ipls.size() && !instr; ++i)
                if (ipls[i].key == k) instr = ipls[i].instr;
        if (!instr) {
            instr = instr_create(ctx, InstrType::kIpl);
            instr->ipl.semantic = semantic;
            instr->ipl.flat = flat;
            instr->ipl.component[0] = key_comp;
            instr->ipl.component[1] = key_comp + 1;
            instr->ipl.dst[0] = value_create(ctx, lowp ? kFx10 : kFp20);
            instr->ipl.dst[0]->def = instr;
            if (lowp) {
                instr->ipl.dst[1] = value_create(ctx, kFx10);
                instr->ipl.dst[1]->def = instr;
            }
            if (!fresh && !ctx.ipl_per_use && !ipls.push({k, instr})) fail(kMemoryMsg);
        }
        return src_value(instr->ipl.dst[lowp ? comp & 1 : 0]);
    }

    SVal input(uint32_t semantic, uint32_t comp, bool flat) {
        SVal v;
        v.kind = Kind::kVal, v.ty = Ty::kF;
        v.ref = {semantic, uint8_t(comp), flat, true};
        v.src.kind = SrcKind::kValue;
        return v;
    }

    // source of a value as the consumer reads it
    Src mat(const SVal& v, Ty want) {
        switch (v.kind) {
        case Kind::kConst: return gconst(const_value(v, want));
        case Kind::kUni:
            return driver_const(want == Ty::kI ? ConstType::kUniformInt : want == Ty::kU ? ConstType::kUniformUint : ConstType::kUniform,
                                v.bits);
        case Kind::kBad: fail("fragment shader reads a merge of differently typed values"); return zero();
        case Kind::kVal: break;
        }
        Src s = v.src;
        if (v.ref.valid) {
            s = input_ipl(v.ref.semantic, v.ref.comp, v.ref.flat, false);
            s.neg = v.src.neg, s.abs = v.src.abs;
        }
        bool vi = v.ty == Ty::kI || v.ty == Ty::kU, wi = want == Ty::kI || want == Ty::kU;
        if (want == Ty::kAny || v.ty == want || (vi && wi)) return s;
        if (v.ty == Ty::kB && wi) return neg(s); // ~0 is -1
        if (v.ty == Ty::kB && want == Ty::kF) {
            fail("fragment shader reads a boolean as float");
            return s;
        }
        if (v.ty == Ty::kB) return s;
        fail(vi ? "fragment shader reads integer bits as float" : "fragment shader reads float bits as integer");
        return s;
    }

    bool same(const SVal& a, const SVal& b) const {
        if (a.kind != b.kind) return false;
        if (a.kind != Kind::kVal) return a.bits == b.bits;
        if (a.ty != b.ty || a.ref.valid != b.ref.valid) return false;
        if (a.ref.valid)
            return a.ref.semantic == b.ref.semantic && a.ref.comp == b.ref.comp && a.ref.flat == b.ref.flat &&
                   src_mods(a.src) == src_mods(b.src);
        return a.src.kind == b.src.kind && src_mods(a.src) == src_mods(b.src) && src_id(a.src) == src_id(b.src);
    }

    // float arithmetic, folded and simplified as nir_opt_algebraic and constant folding do
    SVal fneg(const SVal& a) {
        if (is_c(a)) return cst(a.bits ^ 0x80000000u, Ty::kF);
        SVal r = a;
        if (a.kind == Kind::kUni) r = sval(mat(a, Ty::kF), Ty::kF);
        if (r.ty != Ty::kF) r = sval(mat(r, Ty::kF), Ty::kF);
        r.src.neg = !r.src.neg;
        r.cmp = {};
        return r;
    }
    SVal fabs(const SVal& a) {
        if (is_c(a)) return cst(a.bits & 0x7fffffffu, Ty::kF);
        SVal r = a;
        if (a.kind == Kind::kUni || r.ty != Ty::kF) r = sval(mat(a, Ty::kF), Ty::kF);
        r.src.abs = true, r.src.neg = false;
        r.cmp = {};
        return r;
    }
    SVal fadd(const SVal& a, const SVal& b) {
        if (is_c(a) && is_c(b)) return cstf(const_value(a, Ty::kF) + const_value(b, Ty::kF));
        if (is_c(a) && const_value(a, Ty::kF) == 0.0f) return as_float(b);
        if (is_c(b) && const_value(b, Ty::kF) == 0.0f) return as_float(a);
        return sval(alu2_c(kMad, kCcNone, false, term(mat(a, Ty::kF), one()), term(mat(b, Ty::kF), one())), Ty::kF);
    }
    SVal fsub(const SVal& a, const SVal& b) { return fadd(a, fneg(b)); }
    SVal fmul(const SVal& a, const SVal& b) {
        if (is_c(a) && is_c(b)) return cstf(const_value(a, Ty::kF) * const_value(b, Ty::kF));
        for (uint32_t k = 0; k < 2; ++k) {
            const SVal &c = k ? b : a, &x = k ? a : b;
            if (!is_c(c)) continue;
            float f = const_value(c, Ty::kF);
            if (f == 0.0f) return cstf(0.0f);
            if (f == 1.0f) return as_float(x);
            if (f == -1.0f) return fneg(x);
        }
        return sval(alu2_c(kMad, kCcNone, false, term(mat(a, Ty::kF), mat(b, Ty::kF)), term(zero(), one())), Ty::kF);
    }
    SVal ffma(const SVal& a, const SVal& b, const SVal& c) {
        if (is_c(a) && is_c(b)) return fadd(fmul(a, b), c);
        if ((is_c(a) && const_value(a, Ty::kF) == 0.0f) || (is_c(b) && const_value(b, Ty::kF) == 0.0f)) return as_float(c);
        if (is_c(c) && const_value(c, Ty::kF) == 0.0f) return fmul(a, b);
        if (is_c(a) && const_value(a, Ty::kF) == 1.0f) return fadd(b, c);
        if (is_c(b) && const_value(b, Ty::kF) == 1.0f) return fadd(a, c);
        return sval(alu2_c(kMad, kCcNone, false, term(mat(a, Ty::kF), mat(b, Ty::kF)), term(mat(c, Ty::kF), one())), Ty::kF);
    }
    SVal as_float(const SVal& a) {
        if (is_c(a)) return cstf(const_value(a, Ty::kF));
        if (a.kind == Kind::kUni) return sval(mat(a, Ty::kF), Ty::kF);
        if (a.ty == Ty::kF) return a;
        return sval(mat(a, Ty::kF), Ty::kF);
    }
    SVal fminmax(bool max, const SVal& a, const SVal& b) {
        if (is_c(a) && is_c(b)) {
            float x = const_value(a, Ty::kF), y = const_value(b, Ty::kF);
            return cstf(max ? fm::max(x, y) : fm::min(x, y));
        }
        if (same(a, b)) return as_float(a);
        return sval(alu2_c(max ? kMax : kMin, kCcNone, false, term(mat(a, Ty::kF), one()), term(mat(b, Ty::kF), one())), Ty::kF);
    }
    SVal fsat(const SVal& a) {
        if (is_c(a)) return cstf(fm::min(fm::max(const_value(a, Ty::kF), 0.0f), 1.0f));
        if (a.kind == Kind::kVal && a.ty == Ty::kB) return a;
        if (a.kind == Kind::kVal && a.src.kind == SrcKind::kValue && !a.ref.valid && !src_mods(a.src) && a.src.value->def &&
            a.src.value->def->type == InstrType::kAlu && a.src.value->def->alu.sat)
            return a;
        Term t[2] = {term(mat(a, Ty::kF), one()), term(zero(), one())};
        return sval(alu_c(kMad, kCcNone, true, 2, t), Ty::kF);
    }
    SVal dot(uint32_t n, const SVal* a, const SVal* b) {
        Term t[4];
        uint32_t k = 0;
        float c = 0.0f;
        for (uint32_t i = 0; i < n; ++i) {
            if (is_c(a[i]) && is_c(b[i])) c += const_value(a[i], Ty::kF) * const_value(b[i], Ty::kF);
            else if ((is_c(a[i]) && const_value(a[i], Ty::kF) == 0.0f) || (is_c(b[i]) && const_value(b[i], Ty::kF) == 0.0f)) continue;
            else t[k++] = term(mat(a[i], Ty::kF), mat(b[i], Ty::kF));
        }
        if (!k) return cstf(c);
        if (c != 0.0f) t[k++] = term(gconst(c), one());
        if (k == 1) return fmul(sval(t[0].a, Ty::kF), sval(t[0].b, Ty::kF));
        return sval(alu_c(kMad, kCcNone, false, k, t), Ty::kF);
    }

    // compares give 0.0 / 1.0 (nir_lower_bool_to_float): slt b - a > 0, sge a - b >= 0, seq a - b == 0
    SVal cmp(Cc cc, const SVal& a, const SVal& b, Ty ty) {
        Ty t = ty == Ty::kAny ? Ty::kF : ty;
        if (is_c(a) && is_c(b)) {
            float x = const_value(a, t), y = const_value(b, t);
            return cstb(cc == kCcGt ? y - x > 0.0f : cc == kCcGe ? x - y >= 0.0f : x == y);
        }
        SVal r;
        if (cc == kCcGt) r = sval(alu2_c(kMad, kCcGt, false, term(mat(b, t), one()), term(neg(mat(a, t)), one())), Ty::kB);
        else r = sval(alu2_c(kMad, cc, false, term(mat(a, t), one()), term(neg(mat(b, t)), one())), Ty::kB);
        if (cc == kCcEq) set_cmp(r, a, b, t, 1);
        return r;
    }
    void set_cmp(SVal& r, const SVal& a, const SVal& b, Ty t, uint8_t op) {
        for (uint32_t k = 0; k < 2; ++k) {
            const SVal &c = k ? a : b, &x = k ? b : a;
            if (is_c(c) && !is_c(x)) {
                Src xs = mat(x, t);
                r.cmp = {op, src_id(xs) ^ uint64_t(src_mods(xs)) << 59, const_value(c, t)};
                return;
            }
        }
    }
    SVal slt(const SVal& a, const SVal& b, Ty t = Ty::kF) { return cmp(kCcGt, a, b, t); }
    SVal sge(const SVal& a, const SVal& b, Ty t = Ty::kF) { return cmp(kCcGe, a, b, t); }
    SVal seq(const SVal& a, const SVal& b, Ty t = Ty::kF) { return cmp(kCcEq, a, b, t); }
    SVal sne(const SVal& a, const SVal& b, Ty t = Ty::kF) {
        if (is_c(a) && is_c(b)) return cstb(const_value(a, t == Ty::kAny ? Ty::kF : t) != const_value(b, t == Ty::kAny ? Ty::kF : t));
        SVal eq = seq(a, b, t);
        SVal r = sval(alu2_c(kMad, kCcNone, false, term(neg(mat(eq, Ty::kB)), one()), term(one(), one())), Ty::kB);
        r.cmp = eq.cmp;
        if (r.cmp.op) r.cmp.op = 2;
        return r;
    }

    // booleans as 0.0 / 1.0: and is a product, or a maximum, not a compare with 0
    SVal truth(const SVal& v) {
        if (is_c(v)) return cstb(v.bits != 0);
        if (v.kind == Kind::kVal && v.ty == Ty::kB) return v;
        Ty t = v.kind == Kind::kUni ? Ty::kI : v.ty;
        return sne(v, cst(0, t), t);
    }
    SVal band(const SVal& a, const SVal& b) {
        SVal x = truth(a), y = truth(b);
        if (is_c(x)) return x.bits ? y : x;
        if (is_c(y)) return y.bits ? x : y;
        if (same(x, y)) return x;
        return sval(alu2_c(kMad, kCcNone, false, term(mat(x, Ty::kB), mat(y, Ty::kB)), term(zero(), one())), Ty::kB);
    }
    SVal bor(const SVal& a, const SVal& b) {
        SVal x = truth(a), y = truth(b);
        if (is_c(x)) return x.bits ? x : y;
        if (is_c(y)) return y.bits ? y : x;
        if (same(x, y)) return x;
        return sval(alu2_c(kMax, kCcNone, false, term(mat(x, Ty::kB), one()), term(mat(y, Ty::kB), one())), Ty::kB);
    }
    SVal bnot(const SVal& a) {
        SVal x = truth(a);
        if (is_c(x)) return cstb(!x.bits);
        SVal r = seq(x, cst(0, Ty::kB), Ty::kB);
        r.cmp = x.cmp;
        if (r.cmp.op) r.cmp.op = 3 - r.cmp.op;
        return r;
    }

    // c != 0 ? a : b, -|c| < 0 exactly for c != 0 (fcsel)
    SVal select(const SVal& c, const SVal& a, const SVal& b) {
        if (is_c(c)) return c.bits ? a : b;
        if (same(a, b)) return a;
        Ty t = a.kind == Kind::kVal ? a.ty : b.kind == Kind::kVal ? b.ty : Ty::kAny;
        if (t == Ty::kAny) {
            Ty ha = a.kind == Kind::kConst ? a.ty : Ty::kAny, hb = b.kind == Kind::kConst ? b.ty : Ty::kAny;
            t = ha != Ty::kAny ? ha : hb != Ty::kAny ? hb : Ty::kAny;
            if (t == Ty::kAny && (a.kind == Kind::kUni || b.kind == Kind::kUni)) t = Ty::kF;
            // untyped words: ~0 and 0 are booleans, small ones integers, the rest floats (as const_value())
            if (t == Ty::kAny) {
                auto guess = [](uint32_t v) { return v == ~0u ? Ty::kB : v == 0 ? Ty::kAny : v < 0x01000000u ? Ty::kI : Ty::kF; };
                Ty ga = guess(a.bits), gb = guess(b.bits);
                t = ga == gb || gb == Ty::kAny ? ga : ga == Ty::kAny ? gb : Ty::kF;
            }
        }
        if (a.kind == Kind::kBad || b.kind == Kind::kBad) return a.kind == Kind::kBad ? a : b;
        if (mismatch(a, b)) {
            SVal bad;
            bad.kind = Kind::kBad;
            return bad;
        }
        Ty ct = c.kind == Kind::kUni ? Ty::kI : c.ty;
        if (t == Ty::kB && ct == Ty::kB && is_c(a) && is_c(b)) {
            if (a.bits && !b.bits) return c;
            if (!a.bits && b.bits) return bnot(c);
        }
        if (t == Ty::kF && ct == Ty::kB && is_c(a) && is_c(b) && const_value(a, t) == 1.0f && const_value(b, t) == 0.0f)
            return sval(mat(c, Ty::kB), Ty::kF);
        // c ? -x : x -> x * (c ? -1 : 1): one shared sign, one read of x (lower_csel_negate)
        if (t == Ty::kF && a.kind == Kind::kVal && b.kind == Kind::kVal) {
            for (uint32_t ng = 1; ng <= 2; ++ng) {
                const SVal &n = ng == 1 ? a : b, &p = ng == 1 ? b : a;
                SVal np = fneg(p);
                if (!same(n, np)) continue;
                float o = ng == 1 ? -1.0f : 1.0f;
                return fmul(p, select(c, cstf(o), cstf(-o)));
            }
        }
        Src cs = mat(c, ct);
        cs.abs = true, cs.neg = true;
        Ty mt = t == Ty::kAny ? Ty::kF : t;
        return sval(alu2_c(kCsel, kCcNone, false, term(cs, mat(a, mt)), term(mat(b, mt), one())), t == Ty::kAny ? Ty::kF : t);
    }

    // MFU functions on a private copy: the SFU works in place on a row register
    struct SfuEntry {
        uint64_t key;
        Value* dst;
    };
    Vec<SfuEntry> sfus;
    Src sfu_raw(SfuOp op, Src s) {
        s = mov(ctx, s, false, kFp20);
        Instr* instr = instr_create(ctx, InstrType::kSfu);
        instr->sfu.op = op;
        instr->sfu.src = s.value;
        instr->sfu.dst = value_create(ctx, kFp20);
        instr->sfu.dst->def = instr;
        return src_value(instr->sfu.dst);
    }
    SVal sfu(SfuOp op, const SVal& a) {
        if (is_c(a)) {
            float x = const_value(a, Ty::kF), r = 0.0f;
            switch (op) {
            case kSfuRcp: r = 1.0f / x; break;
            case kSfuRsq: r = 1.0f / fm::sqrt(x); break;
            case kSfuSqrt: r = fm::sqrt(x); break;
            case kSfuLg2: r = fm::log2(x); break;
            case kSfuEx2: r = fm::exp2(x); break;
            case kSfuFrc: r = fm::fract(x); break;
            default: break;
            }
            return cstf(r);
        }
        Src s = mat(a, Ty::kF);
        uint64_t k = (src_id(s) * 31 + src_mods(s)) * 16 + op + (uint64_t(s.kind) << 60);
        for (uint32_t i = 0; i < sfus.size(); ++i)
            if (sfus[i].key == k) return sval(src_value(sfus[i].dst), Ty::kF);
        Src r;
        if (op == kSfuEx2) {
            r = sfu_raw(kSfuPreEx2, s);
            Instr* instr = instr_create(ctx, InstrType::kSfu);
            instr->sfu.op = kSfuEx2;
            instr->sfu.src = r.value;
            instr->sfu.dst = value_create(ctx, kFp20);
            instr->sfu.dst->def = instr;
            r = src_value(instr->sfu.dst);
        } else {
            r = sfu_raw(op, s);
        }
        if (!sfus.push({k, r.value})) fail(kMemoryMsg);
        return sval(r, Ty::kF);
    }

    SVal ffloor(const SVal& a) {
        if (is_c(a)) return cstf(fm::floor(const_value(a, Ty::kF)));
        return fsub(a, sfu(kSfuFrc, a));
    }
    SVal fpow(const SVal& a, const SVal& b) {
        if (is_c(a) && is_c(b)) return cstf(fm::pow(const_value(a, Ty::kF), const_value(b, Ty::kF)));
        if (is_c(b)) {
            float e = const_value(b, Ty::kF);
            if (e == 1.0f) return as_float(a);
            if (e == 2.0f) return fmul(a, a);
            if (e == 4.0f) {
                SVal sq = fmul(a, a);
                return fmul(sq, sq);
            }
        }
        if (is_c(a) && const_value(a, Ty::kF) == 2.0f) return sfu(kSfuEx2, b);
        return sfu(kSfuEx2, fmul(sfu(kSfuLg2, a), b));
    }
    // nir_opt_algebraic lowered_sincos: c 0.5 sine, 0.75 cosine
    SVal sincos(const SVal& a, float c) {
        if (is_c(a)) return cstf(c == 0.5f ? fm::sin(const_value(a, Ty::kF)) : fm::cos(const_value(a, Ty::kF)));
        SVal x = fsub(fmul(cstf(2.0f), sfu(kSfuFrc, fadd(fmul(cstf(0.5f / kPi), a), cstf(c)))), cstf(1.0f));
        x = fmul(fsub(x, fmul(x, fabs(x))), cstf(4.0f));
        return ffma(ffma(x, fabs(x), fneg(x)), cstf(0.225f), x);
    }
    SVal ftrunc(const SVal& a) {
        if (is_c(a)) return cstf(fm::trunc(const_value(a, Ty::kF)));
        SVal f = ffloor(fabs(a));
        return select(slt(a, cstf(0.0f)), fneg(f), f);
    }
    SVal fround(const SVal& a) {
        if (is_c(a)) return cstf(fm::round_even(const_value(a, Ty::kF)));
        SVal fr = sfu(kSfuFrc, a), fl = ffloor(a);
        SVal half = select(seq(fr, cstf(0.5f)), fmul(sfu(kSfuFrc, fmul(fl, cstf(0.5f))), cstf(2.0f)), cstf(0.0f));
        return fadd(fl, select(slt(cstf(0.5f), fr), cstf(1.0f), half));
    }
    SVal fsign(const SVal& a) {
        if (is_c(a)) {
            float x = const_value(a, Ty::kF);
            return cstf(x > 0.0f ? 1.0f : x < 0.0f ? -1.0f : 0.0f);
        }
        return fsub(as_float(sval(mat(slt(cstf(0.0f), a), Ty::kB), Ty::kF)), as_float(sval(mat(slt(a, cstf(0.0f)), Ty::kB), Ty::kF)));
    }
    SVal b2f(const SVal& b) {
        SVal t = truth(b);
        if (is_c(t)) return cstf(t.bits ? 1.0f : 0.0f);
        return sval(mat(t, Ty::kB), Ty::kF);
    }

    // integer division truncates; the reciprocal is approximate (-36 / -36 was 0.9999), the remainder of the
    // magnitudes corrects the quotient
    SVal idiv(const SVal& n, const SVal& d) {
        SVal an = fabs(n), ad = fabs(d);
        SVal q = ftrunc(fmul(an, sfu(kSfuRcp, ad)));
        SVal r = fsub(an, fmul(q, ad));
        q = select(sge(r, ad), fadd(q, cstf(1.0f)), q);
        q = select(slt(r, cstf(0.0f)), fadd(q, cstf(-1.0f)), q);
        SVal ng = slt(fmul(n, d), cstf(0.0f));
        return select(ng, fneg(q), q);
    }

    // Fragment depth: the MFU fetch gives the 20 bit window depth as two fx10 halves, NVIDIA expands it as
    // l/4096 + h/4 + (l < 0)/1024 + (h < 0)
    SVal frag_depth() {
        if (!ctx.zfetch) {
            ctx.zfetch = instr_create(ctx, InstrType::kZFetch);
            for (uint32_t i = 0; i < 2; ++i) {
                ctx.zfetch->zfetch.dst[i] = value_create(ctx, kFx10);
                ctx.zfetch->zfetch.dst[i]->def = ctx.zfetch;
            }
        }
        Src l = src_value(ctx.zfetch->zfetch.dst[0]), h = src_value(ctx.zfetch->zfetch.dst[1]);
        Term terms[4] = {
            term(l, gconst(1.0f / 4096)),
            term(h, gconst(0.25f)),
            term(alu2_c(kMad, kCcGt, false, term(neg(l), one()), term(zero(), one())), gconst(1.0f / 1024)),
            term(alu2_c(kMad, kCcGt, false, term(neg(h), one()), term(zero(), one())), one()),
        };
        return sval(alu_c(kMad, kCcNone, false, 4, terms), Ty::kF);
    }

    // Window position: posx, posy count integer pixel centres from 8192 (NVIDIA cgc, grate driver with
    // integer pixel centres and the upper left origin); FragCoord has half integer centres, y in the target
    // orientation by the driver's scale and offset. UNVERIFIED: three term sums in one MAD, posy orientation
    SVal frag_coord(uint32_t comp) {
        switch (comp) {
        case 0: {
            Term t[3] = {term(src_special(SrcKind::kPosX), one()), term(gconst(-8192.0f), one()), term(gconst(0.5f), one())};
            return sval(alu_c(kMad, kCcNone, false, 3, t), Ty::kF);
        }
        case 1: {
            Src s = driver_const(ConstType::kFragCoordYScale, 0);
            Term t[3] = {term(src_special(SrcKind::kPosY), s), term(gconst(-8192.0f), s),
                         term(driver_const(ConstType::kFragCoordYOffset, 0), one())};
            return sval(alu_c(kMad, kCcNone, false, 3, t), Ty::kF);
        }
        case 2: return frag_depth();
        default:
            // 1 / clip w, the position w is interpolated like a varying
            return sfu(kSfuRcp, input(semantic(sh::Sem::kPosition, 0), 3, false));
        }
    }

    // dFdx / dFdy: the value is written to the quad exchange register, the four pixels (TL, TR, BL, BR) read
    // back two packets later as NVIDIA computes: dx = (TR + BR - TL - BL) / 2, dy = (BL + BR - TL - TR) / 2.
    // dy is down the window, FragCoord.y follows the driver's scale.
    SVal derivative(const SVal& v, bool y) {
        if (is_c(v)) return cstf(0.0f);
        ctx.uses_quad = true;
        Term wterm[2] = {term(mat(v, Ty::kF), one()), term(zero(), one())};
        Instr* w = alu(ctx, kMad, kCcNone, false, 2, wterm, kFp20);
        w->alu.quad_write = true;
        Src q[4];
        for (uint32_t i = 0; i < 4; ++i) {
            q[i] = src_value(w->alu.dst);
            q[i].kind = SrcKind::kQuad;
            q[i].const_reg = i;
        }
        Src f = y ? driver_const(ConstType::kFragCoordYScale, 0) : one();
        Term terms[4] = {term(y ? q[2] : q[1], f), term(q[3], f), term(neg(q[0]), f), term(neg(y ? q[1] : q[2]), f)};
        Instr* d = alu(ctx, kMad, kCcNone, false, 4, terms, kFp20);
        d->alu.scale = 3;
        return sval(src_value(d->alu.dst), Ty::kF);
    }

    SVal front_face() {
        if (!have_face) {
            // pface is zero for back facing primitives
            face = sval(alu2_c(kMad, kCcGt, false, term(src_special(SrcKind::kFace), one()), term(zero(), one())), Ty::kB);
            have_face = true;
        }
        return face;
    }

    // ---- registers and control flow ----

    SVal exec() {
        SVal e = fn_running;
        for (uint32_t i = 0; i < loops.size(); ++i) e = band(e, loops[i].active);
        return e;
    }

    // x without the lanes r
    SVal minus(const SVal& x, const SVal& r) {
        if (same(x, r) || (is_c(r) && r.bits)) return cstb(false);
        return band(x, bnot(r));
    }

    // the innermost dynamic frame logs; static frames are transparent
    void log_any(uint32_t slot) {
        for (uint32_t i = uint32_t(ifs.size()); i-- > 0;) {
            const IfFrame& f = ifs[i];
            if (f.is_static) continue;
            uint32_t ser = f.in_else ? f.else_serial : f.then_serial;
            if (logged[slot] == ser) return;
            logged[slot] = ser;
            if (!undo.push({slot, regs[slot]})) fail(kMemoryMsg);
            return;
        }
    }
    void set_slot(uint32_t slot, const SVal& v) {
        log_any(slot);
        regs[slot] = v;
    }
    // data writes of lanes that left a loop or returned keep the old value
    // Writes are not guarded: lanes that break, continue or return leave their registers in loop_left, loop_cont
    // and ret_left, merged back at EndLoop and the end
    void write(uint32_t slot, const SVal& v) { set_slot(slot, v); }

    // lanes leaving here relative to loop level k (loops.size(): the whole shader): the ifs opened in it and running
    SVal leave_cond(uint32_t k) {
        SVal b = k == loops.size() ? fn_running : cstb(true);
        for (uint32_t i = k == loops.size() ? 0 : loops[k].base; i < path.size(); ++i) b = band(b, path[i]);
        for (uint32_t j = k == loops.size() ? 0 : k; j < loops.size(); ++j) b = band(b, loops[j].active);
        return b;
    }
    void capture(const SVal& b, SVal* dst, bool& valid, uint32_t from, uint32_t to) {
        for (uint32_t i = from; i < to && !ctx.error; ++i) dst[i - from] = valid ? select(b, regs[i], dst[i - from]) : regs[i];
        valid = true;
    }

    void begin_if(const SVal& c) {
        IfFrame f{};
        f.is_static = false;
        f.cond = c;
        f.then_start = uint32_t(undo.size());
        f.then_serial = ++serial;
        f.else_serial = ++serial;
        if (!ifs.push(f) || !path.push(c)) fail(kMemoryMsg);
    }

    // then values aside, the registers back to their values before the if
    void to_else(IfFrame& f) {
        f.else_start = uint32_t(undo.size());
        f.snap_start = uint32_t(snap.size());
        for (uint32_t i = f.then_start; i < f.else_start; ++i) {
            if (!snap.push(regs[undo[i].slot])) fail(kMemoryMsg);
            regs[undo[i].slot] = undo[i].old;
        }
        f.in_else = true;
        path[path.size() - 1] = bnot(f.cond);
    }

    void end_if() {
        IfFrame f = ifs[ifs.size() - 1];
        if (!f.in_else) to_else(f);
        uint32_t end = uint32_t(undo.size());
        // each slot once: its value before the if, after then, after else
        struct M {
            uint32_t slot;
            SVal pre, then_v;
        };
        Vec<M> ms;
        for (uint32_t i = f.then_start; i < f.else_start; ++i)
            if (!ms.push({undo[i].slot, undo[i].old, snap[f.snap_start + i - f.then_start]})) fail(kMemoryMsg);
        for (uint32_t i = f.else_start; i < end; ++i) {
            bool have = false;
            for (uint32_t k = 0; k < ms.size() && !have; ++k) have = ms[k].slot == undo[i].slot;
            if (!have && !ms.push({undo[i].slot, undo[i].old, undo[i].old})) fail(kMemoryMsg);
        }
        Vec<SVal> merged;
        if (!merged.resize(ms.size())) fail(kMemoryMsg);
        for (uint32_t k = 0; k < ms.size() && !ctx.error; ++k)
            merged[k] = select(f.cond, ms[k].then_v, regs[ms[k].slot]);
        for (uint32_t k = 0; k < ms.size() && !ctx.error; ++k) regs[ms[k].slot] = ms[k].pre;
        undo.resize(f.then_start);
        snap.resize(f.snap_start);
        ifs.pop();
        path.pop();
        for (uint32_t k = 0; k < ms.size() && !ctx.error; ++k) set_slot(ms[k].slot, merged[k]);
    }

    // ---- operands ----

    uint32_t slot_of(sh::File file, uint32_t index, uint32_t comp) {
        return file == sh::File::kTemp ? index * 4 + comp : out_base + index * 4 + comp;
    }

    const sh::TempArray* array_of(uint32_t index) {
        for (uint32_t i = 0; i < m.arrays.size(); ++i)
            if (index >= m.arrays[i].first && index < m.arrays[i].first + m.arrays[i].len) return &m.arrays[i];
        return nullptr;
    }

    SVal rel_index(uint32_t r, uint8_t comp) {
        if (r >= m.temps) {
            fail("fragment shader relative index out of range");
            return cst(0, Ty::kI);
        }
        return regs[r * 4 + comp];
    }

    // relative reads as select chains over the elements (force_indirect_unrolling)
    template <class F> SVal rel_chain(const SVal& idx, uint32_t first, uint32_t len, uint32_t base, F&& elem) {
        if (is_c(idx)) {
            int64_t e = int64_t(base) + int32_t(const_value(idx, Ty::kI));
            if (e < int64_t(first) || e >= int64_t(first) + len) return cst(0, Ty::kAny);
            return elem(uint32_t(e));
        }
        if (len > kMaxSelectChain) {
            fail("fragment shader relative addressing of a large array");
            return cst(0, Ty::kAny);
        }
        SVal r = elem(first);
        for (uint32_t e = first + 1; e < first + len && !ctx.error; ++e)
            r = select(sge(idx, cstf(float(int64_t(e) - int64_t(base)) - 0.5f), Ty::kI), elem(e), r);
        return r;
    }

    SVal input_value(uint32_t i, uint32_t comp) {
        if (i >= m.inputs.size()) {
            fail("fragment shader input out of range");
            return cstf(0.0f);
        }
        const sh::Io& io = m.inputs[i];
        bool flat = io.interp == sh::Interp::kFlat;
        switch (io.sem) {
        case sh::Sem::kFragCoord: return frag_coord(comp);
        case sh::Sem::kFrontFace: return comp ? cst(0, Ty::kB) : front_face();
        case sh::Sem::kColor:
            if (key.flat_colors) flat = true;
            if (key.two_side)
                return select(front_face(), input(semantic(sh::Sem::kColor, io.index), comp, flat),
                              input(semantic(sh::Sem::kBackColor, io.index), comp, flat));
            return input(semantic(io.sem, io.index), comp, flat);
        case sh::Sem::kGeneric:
        case sh::Sem::kTexCoord:
        case sh::Sem::kFog:
        case sh::Sem::kPointCoord:
        case sh::Sem::kClipDist: return input(semantic(io.sem, io.index), comp, flat);
        default: fail("unsupported fragment shader input"); return cstf(0.0f);
        }
    }

    SVal fetch(const sh::Src& s, uint32_t comp, bool mods) {
        uint8_t ch = sh::swz_comp(s.swizzle, uint8_t(comp));
        SVal v;
        switch (s.file) {
        case sh::File::kNone: v = cst(0, Ty::kAny); break;
        case sh::File::kImm:
            v = cst(s.index * 4 + ch < m.imm.size() ? m.imm[s.index * 4 + ch] : 0, Ty::kAny);
            break;
        case sh::File::kInput:
            if (s.rel != sh::kNoRel) return fail("indirect fragment shader input"), cstf(0.0f);
            v = input_value(s.index, ch);
            break;
        case sh::File::kConst: {
            if (s.buf != 0) return fail("fragment shader constant buffer other than 0"), cstf(0.0f);
            uint32_t vec4s = 0;
            for (uint32_t i = 0; i < m.cbufs.size(); ++i)
                if (m.cbufs[i].binding == 0) vec4s = m.cbufs[i].vec4s;
            auto uni = [&](uint32_t e) {
                SVal u;
                u.kind = Kind::kUni, u.bits = e * 4 + ch;
                return u;
            };
            if (s.rel == sh::kNoRel) v = uni(s.index);
            else v = rel_chain(rel_index(s.rel, s.rel_comp), s.index, vec4s > s.index ? vec4s - s.index : 0, s.index, uni);
            break;
        }
        case sh::File::kTemp:
        case sh::File::kOutput: {
            sh::File f = s.file;
            uint32_t limit = f == sh::File::kTemp ? m.temps : uint32_t(m.outputs.size());
            if (s.rel == sh::kNoRel) {
                if (s.index >= limit) return fail("fragment shader register out of range"), cstf(0.0f);
                v = regs[slot_of(f, s.index, ch)];
                break;
            }
            const sh::TempArray* a = f == sh::File::kTemp ? array_of(s.index) : nullptr;
            if (!a) return fail("fragment shader relative register outside an array"), cstf(0.0f);
            v = rel_chain(rel_index(s.rel, s.rel_comp), a->first, a->len, s.index,
                          [&](uint32_t e) { return regs[slot_of(f, e, ch)]; });
            break;
        }
        }
        if (mods && (s.abs || s.neg)) {
            if (is_c(v)) v.bits = (s.abs ? v.bits & 0x7fffffffu : v.bits) ^ (s.neg ? 0x80000000u : 0);
            else {
                if (s.abs) v = fabs(v);
                if (s.neg) v = fneg(v);
            }
        }
        return v;
    }

    void store_dst(const sh::Dst& d, const SVal* res) {
        for (uint32_t c = 0; c < 4; ++c) {
            if (!(d.mask >> c & 1)) continue;
            if (d.file == sh::File::kNone) continue;
            uint32_t limit = d.file == sh::File::kTemp ? m.temps : uint32_t(m.outputs.size());
            if (d.file != sh::File::kTemp && d.file != sh::File::kOutput) return void(fail("unsupported fragment shader destination"));
            if (d.rel == sh::kNoRel) {
                if (d.index >= limit) return void(fail("fragment shader register out of range"));
                write(slot_of(d.file, d.index, c), res[c]);
                if (d.file == sh::File::kOutput) written[d.index] = 1;
                continue;
            }
            const sh::TempArray* a = d.file == sh::File::kTemp ? array_of(d.index) : nullptr;
            if (!a) return void(fail("fragment shader relative register outside an array"));
            SVal idx = rel_index(d.rel, d.rel_comp);
            if (is_c(idx)) {
                int64_t e = int64_t(d.index) + int32_t(const_value(idx, Ty::kI));
                if (e >= a->first && e < int64_t(a->first) + a->len) write(slot_of(d.file, uint32_t(e), c), res[c]);
                continue;
            }
            if (a->len > kMaxSelectChain) return void(fail("fragment shader relative addressing of a large array"));
            for (uint32_t e = a->first; e < a->first + a->len; ++e) {
                uint32_t slot = slot_of(d.file, e, c);
                write(slot, select(seq(idx, cstf(float(int64_t(e) - int64_t(d.index))), Ty::kI), res[c], regs[slot]));
            }
        }
    }

    // ---- textures ----

    // interpolated or computed coordinates are placed for the lookup directly, private_tex_coords() copies
    // those other instructions read too
    static bool coord_in_place(const Value* v) {
        const Instr* def = v->def;
        return !v->tex_coord && def &&
               (def->type == InstrType::kIpl || (def->type == InstrType::kAlu && !def->alu.kill && !def->alu.quad_write));
    }

    // the native lookup: s, t (2D) or s, t, q/r (projective, cube) and an optional bias
    void emit_tex(uint32_t unit, const SVal* coord, uint32_t ncoord, uint32_t rcp_reg, const SVal* bias, bool raw, SVal* out) {
        Instr* instr = instr_create(ctx, InstrType::kTex);
        instr->tex.sampler = unit;
        ctx.prog->samplers_used |= uint16_t(1u << unit);

        // projective and cube lookups read s, t, q/r from row registers 0..2, which the MFU overwrites:
        // interpolated values in place, else copies
        if (rcp_reg) {
            instr->tex.rcp_reg = rcp_reg;
            for (uint32_t i = 0; i < 3; ++i) {
                Src c = mat(coord[i < ncoord ? i : ncoord - 1], Ty::kF);
                bool in_place = c.kind == SrcKind::kValue && !c.neg && !c.abs && !c.x2 && c.value->prec == kFp20 &&
                                coord_in_place(c.value);
                instr->tex.coord[i] = in_place ? c.value : mov(ctx, c, false, kFp20).value;
                instr->tex.coord[i]->tex_coord = true;
            }
        }

        // Coordinates and bias are read from fp20 row registers. Interpolated coordinates are consumed in place,
        // both or none of them; lookups without bias at the same pair share it
        Src c[2];
        bool in_place = true, shared = false;
        for (uint32_t i = 0; i < 2 && !rcp_reg; ++i) {
            c[i] = mat(coord[i], Ty::kF);
            in_place &= c[i].kind == SrcKind::kValue && !c[i].neg && !c[i].abs && !c[i].x2 && c[i].value->prec == kFp20;
        }
        if (in_place && !rcp_reg && !bias && ctx.share_coords) {
            for (Instr* other = ctx.instrs.first; other; other = other->next)
                shared |= other != instr && other->type == InstrType::kTex && !other->tex.rcp_reg && !other->tex.bias &&
                          other->tex.coord[0] == c[0].value && other->tex.coord[1] == c[1].value;
        }
        // interpolated coordinates another lookup consumes are interpolated again next to this one (as cgc): an
        // MFU word instead of a copy, the lookup can run in the batch of the interpolation
        bool reinterpolate = ctx.reinterpolate && in_place && !shared && !rcp_reg;
        for (uint32_t i = 0; i < 2 && reinterpolate; ++i) {
            const Instr* def = c[i].value->def;
            reinterpolate &= def && def->type == InstrType::kIpl && !coord_in_place(c[i].value);
        }
        for (uint32_t i = 0; i < 2 && reinterpolate; ++i) {
            const Instr* def = c[i].value->def;
            c[i] = input_ipl(def->ipl.semantic, def->ipl.component[0], def->ipl.flat, true);
        }
        for (uint32_t i = 0; i < 2 && in_place && !rcp_reg; ++i) in_place = shared || coord_in_place(c[i].value);
        for (uint32_t i = 0; i < 2 && !rcp_reg; ++i) {
            instr->tex.coord[i] = in_place ? c[i].value : mov(ctx, c[i], false, kFp20).value;
            instr->tex.coord[i]->tex_coord = true;
        }
        if (bias) instr->tex.bias = mov(ctx, mat(*bias, Ty::kF), false, kFp20).value;

        for (uint32_t i = 0; i < 4; ++i) {
            instr->tex.dst[i] = value_create(ctx, kFx10);
            instr->tex.dst[i]->def = instr;
        }
        for (uint32_t i = 0; i < 4; ++i) {
            uint32_t swz = unit < kNumSamplers && !raw ? key.tex_swizzle[unit][i] : 0;
            if (!swz) out[i] = sval(src_value(instr->tex.dst[i]), Ty::kF);
            else if (swz - 1 <= abi::kPipeSwzA) out[i] = sval(src_value(instr->tex.dst[swz - 1]), Ty::kF);
            else out[i] = cstf(swz - 1 == abi::kPipeSwz1 ? 1.0f : 0.0f);
        }
    }

    bool tex_op(const sh::Inst& in, SVal* out) {
        uint32_t unit = in.unit;
        sh::TexTarget tg = in.target;
        if (unit >= kNumSamplers || unit == kLogicOpUnit) return fail("fragment shader sampler unit out of range");

        // sizes of the bound view's base level (lod 0 only)
        if (in.op == Op::kTxs) {
            SVal lod = fetch(in.src[0], 0, false);
            if (!is_c(lod) || lod.bits) return fail("fragment shader texture size of a level other than 0");
            for (uint32_t i = 0; i < 4; ++i)
                out[i] = i < 2 ? sval(driver_const(ConstType::kTexSize, unit * 2 + i), Ty::kF) : cst(1, Ty::kI);
            // a float constant read as integer: the value is the size
            for (uint32_t i = 0; i < 2; ++i) out[i].ty = Ty::kI;
            return true;
        }
        if (in.op != Op::kTex && in.op != Op::kTxb && in.op != Op::kTxp)
            return fail("unsupported fragment shader texture operation");
        if (sh::has_tex_offset(in)) return fail("fragment shader texel offsets");

        bool shadow = false, cube = false, rect = false, one_d = false;
        uint32_t nc = 2;
        switch (tg) {
        case sh::TexTarget::k2D: break;
        case sh::TexTarget::kShadow2D: shadow = true; break;
        case sh::TexTarget::kRect: rect = true; break;
        case sh::TexTarget::kShadowRect: rect = shadow = true; break;
        case sh::TexTarget::k1D: one_d = true, nc = 1; break;
        case sh::TexTarget::kShadow1D: one_d = shadow = true, nc = 1; break;
        case sh::TexTarget::kCube: cube = true, nc = 3; break;
        case sh::TexTarget::kShadowCube: cube = shadow = true, nc = 3; break;
        default: return fail("unsupported fragment shader texture target");
        }
        SVal co[4], ref, bias, q;
        bool has_bias = in.op == Op::kTxb, proj = in.op == Op::kTxp;
        for (uint32_t i = 0; i < nc; ++i) co[i] = as_float(fetch(in.src[0], i, true));
        if (shadow) ref = as_float(fetch(in.src[0], nc, true));
        if (proj) q = as_float(fetch(in.src[0], 3, true));
        if (has_bias) bias = as_float(fetch(in.src[1], 0, true));
        if (proj && cube) return fail("unsupported fragment shader texture operation");

        // 2D projective lookups are native (texture2DProj), the others divide first (lower_txp)
        if (proj && (one_d || rect)) {
            SVal r = sfu(kSfuRcp, q);
            for (uint32_t i = 0; i < nc; ++i) co[i] = fmul(co[i], r);
            if (shadow) ref = fmul(ref, r);
            proj = false;
        }
        // 1D as 2D of the one texel high texture, t = s * width keeps the footprint (lower_tex_1d)
        if (one_d) {
            co[1] = fmul(co[0], sval(driver_const(ConstType::kTexDescSize, unit * 2), Ty::kF));
            nc = 2;
        }
        // rectangles scale by the inverse size (lower_rect)
        if (rect)
            for (uint32_t i = 0; i < 2; ++i) co[i] = fmul(co[i], sval(driver_const(ConstType::kTexScale, unit * 2 + i), Ty::kF));
        // shadow compare in the program: the reference against the raw texel (nir_lower_tex_shadow)
        if (shadow && proj) ref = fmul(ref, sfu(kSfuRcp, q));

        // the sampler's LOD bias as a TEX bias
        if (key.tex_lod_bias[unit] != 0.0f) {
            bias = has_bias ? fadd(bias, cstf(key.tex_lod_bias[unit])) : cstf(key.tex_lod_bias[unit]);
            has_bias = true;
        }

        // wraps the sampler can't do: repeat fract(c), mirrored repeat 1 - |2 fract(c / 2) - 1| (lower_tex_wrap)
        const uint8_t* wrap = key.tex_wrap[unit];
        SVal inside;
        bool have_inside = false;
        if (wrap[0] || wrap[1]) {
            if (proj) {
                SVal r = sfu(kSfuRcp, q);
                for (uint32_t i = 0; i < nc; ++i) co[i] = fmul(co[i], r);
                proj = false;
            }
            for (uint32_t i = 0; i < 2; ++i) {
                Wrap w = Wrap(wrap[i]);
                if (w == Wrap::kRepeat) co[i] = sfu(kSfuFrc, co[i]);
                else if (w == Wrap::kMirror) {
                    SVal t = fmul(sfu(kSfuFrc, fmul(co[i], cstf(0.5f))), cstf(2.0f));
                    co[i] = fsub(cstf(1.0f), fabs(fadd(t, cstf(-1.0f))));
                } else if (w == Wrap::kBorder) {
                    SVal inn = band(sge(co[i], cstf(0.0f)), slt(co[i], cstf(1.0f)));
                    inside = have_inside ? band(inside, inn) : inn;
                    have_inside = true;
                } else if (w == Wrap::kClamp) {
                    co[i] = fsat(co[i]);
                    if (!have_inside) inside = cstb(true), have_inside = true;
                }
            }
        }

        SVal res[4];
        bool raw = shadow || (key.tex_depth >> unit & 1);
        if (proj) co[2] = q;
        emit_tex(unit, co, cube ? 3 : proj ? 3 : 2, cube ? 10 : proj ? 2 : 0, has_bias ? &bias : nullptr, raw, res);

        // D16 sampled as LA88: depth = A + (L - A) / 257 from the two bytes, then the view swizzle of the depth
        // (lower_tex_depth)
        if (key.tex_depth >> unit & 1) {
            SVal d = ffma(fsub(res[0], res[3]), cstf(1.0f / 257.0f), res[3]);
            for (uint32_t k = 0; k < 4; ++k) {
                uint32_t swz = key.tex_swizzle[unit][k] ? key.tex_swizzle[unit][k] - 1u : k;
                res[k] = shadow || swz == abi::kPipeSwzR ? d : swz == abi::kPipeSwz1 || swz == abi::kPipeSwzA ? cstf(1.0f) : cstf(0.0f);
            }
        }
        if (shadow) {
            SVal cmpr = fsat(ref), t = res[0], r;
            switch (abi::PipeCompare(key.tex_compare[unit])) {
            case abi::PipeCompare::kNever: r = cstb(false); break;
            case abi::PipeCompare::kAlways: r = cstb(true); break;
            case abi::PipeCompare::kEqual: r = seq(cmpr, t); break;
            case abi::PipeCompare::kNotEqual: r = sne(cmpr, t); break;
            case abi::PipeCompare::kGreater: r = slt(t, cmpr); break;
            case abi::PipeCompare::kGreaterEqual: r = sge(cmpr, t); break;
            case abi::PipeCompare::kLess: r = slt(cmpr, t); break;
            case abi::PipeCompare::kLessEqual: r = sge(t, cmpr); break;
            }
            SVal v = b2f(r);
            for (uint32_t k = 0; k < 4; ++k) {
                uint32_t swz = key.tex_swizzle[unit][k] ? key.tex_swizzle[unit][k] - 1u : k;
                res[k] = swz == abi::kPipeSwzR ? v : swz == abi::kPipeSwzA || swz == abi::kPipeSwz1 ? cstf(1.0f) : cstf(0.0f);
            }
        }

        if (have_inside) {
            const float* bc = key.tex_border[unit];
            SVal weight;
            bool have_weight = false;
            // bilinear: the clamped lookup repeats the edge texels, the border taps weigh
            // o = sat(0.5 - s w) + sat(s w - w + 0.5) per axis
            if (key.tex_border_linear >> unit & 1) {
                weight = cstf(1.0f), have_weight = true;
                for (uint32_t i = 0; i < 2; ++i) {
                    if (Wrap(wrap[i]) != Wrap::kBorder && Wrap(wrap[i]) != Wrap::kClamp) continue;
                    SVal w = sval(driver_const(ConstType::kTexSize, unit * 2 + i), Ty::kF);
                    SVal u = fmul(co[i], w);
                    SVal o = fadd(fsat(fsub(cstf(0.5f), u)), fsat(fadd(fsub(u, w), cstf(0.5f))));
                    weight = fmul(weight, fsub(cstf(1.0f), fsat(o)));
                }
            }
            for (uint32_t k = 0; k < 4; ++k) {
                SVal b = cstf(bc[k]);
                res[k] = have_weight ? ffma(fsub(res[k], b), weight, b) : select(inside, res[k], b);
            }
        }
        for (uint32_t k = 0; k < 4; ++k) out[k] = res[k];
        if (in.dst.sat)
            for (uint32_t k = 0; k < 4; ++k) out[k] = fsat(out[k]);
        return true;
    }

    // ---- discard ----

    // Flattened else branches AND the negated conditions of the earlier branches: x == 2 && !(x == 1) (ioq3
    // u_AlphaTest). With x == c among the factors, any factor implied by it is redundant (drop_exclusive_guards)
    void kill(const SVal& c) {
        Vec<SVal> leaves;
        for (uint32_t i = 0; i < path.size(); ++i) (void)leaves.push(path[i]);
        SVal e = exec();
        if (!is_c(e)) (void)leaves.push(e);
        (void)leaves.push(truth(c));
        if (leaves.failed()) return void(fail(kMemoryMsg));
        uint32_t n = uint32_t(leaves.size());
        Vec<uint8_t> drop;
        if (!drop.resize(n)) return void(fail(kMemoryMsg));
        for (uint32_t j = 0; j < n; ++j) {
            const Cmp& eq = leaves[j].cmp;
            if (eq.op != 1 || is_c(leaves[j])) continue;
            for (uint32_t i = 0; i < n; ++i) {
                const Cmp& o = leaves[i].cmp;
                if (i == j || drop[i] || o.x != eq.x) continue;
                if ((o.op == 1 && o.c == eq.c && i > j) || (o.op == 2 && o.c != eq.c)) drop[i] = 1;
            }
        }
        SVal cond = cstb(true);
        for (uint32_t i = 0; i < n; ++i)
            if (!drop[i]) cond = band(cond, leaves[i]);
        if (is_c(cond) && !cond.bits) return;
        Term terms[2] = {term(is_c(cond) ? one() : mat(cond, Ty::kB), one()), term(zero(), one())};
        Instr* k = alu(ctx, kMad, kCcNone, false, 2, terms, kFp20);
        k->alu.kill = true;
        k->alu.dst = nullptr;
        if (!ctx.kills.push(k)) fail(kMemoryMsg);
        ctx.prog->discards = true;
    }

    // ---- outputs ----

    bool fmt_8bit_unorm(abi::PipeFmt f) {
        switch (f) {
        case abi::PipeFmt::kB8G8R8A8Unorm:
        case abi::PipeFmt::kR8G8B8A8Unorm:
        case abi::PipeFmt::kR8Unorm:
        case abi::PipeFmt::kR8G8Unorm: return true;
        default: return false;
        }
    }

    // a channel read straight from a colour texture is an exact fx10 byte
    bool fx10_tex_channel(const SVal& v) {
        if (v.kind != Kind::kVal || v.ref.valid || v.src.kind != SrcKind::kValue || src_mods(v.src)) return false;
        const Value* x = v.src.value;
        const Instr* d = x->def;
        if (d && d->type == InstrType::kAlu && d->alu.sat && d->alu.op == kMad && mov_like(d)) {
            x = d->alu.term[0].a.value;
            d = x->def;
        }
        if (!d || d->type != InstrType::kTex) return false;
        uint32_t unit = d->tex.sampler;
        return unit < kNumSamplers && !(key.tex_depth >> unit & 1) && !key.tex_compare[unit];
    }
    static bool mov_like(const Instr* d) {
        const Term* t = d->alu.term;
        return d->alu.num_terms == 2 && t[0].a.kind == SrcKind::kValue && !src_mods(t[0].a) && t[0].b.kind == SrcKind::kOne &&
               !src_mods(t[0].b) && t[1].a.kind == SrcKind::kZero;
    }

    // table coordinate of a unorm fx10 byte v = m / 256, m = round(n * 256 / 255):
    // (n + 0.5) / 256 = v + (0.5 - (m > 128)) / 256, exact in fp20
    SVal logicop_coord_fx10(const SVal& v) {
        SVal t = fsat(ffma(v, cstf(512.0f), cstf(-257.0f)));
        return ffma(t, cstf(-1.0f / 256), fadd(v, cstf(0.5f / 256)));
    }

    // glLogicOp on 8 bit unorm colour buffers: the driver binds a 256 x 256 table of the function's result bytes
    // f(src, dst) to the last sampler unit, each channel the nearest texel at (round(src * 255), round(dst * 255))
    void logicop(uint32_t cbuf, SVal* src, const SVal* dst) {
        for (uint32_t c = 0; c < 4 && !ctx.error; ++c) {
            SVal co[2];
            co[0] = fx10_tex_channel(src[c]) ? logicop_coord_fx10(src[c])
                                             : fadd(fmul(fsat(src[c]), cstf(255.0f / 256)), cstf(0.5f / 256));
            co[1] = logicop_coord_fx10(dst[c]);
            SVal r[4];
            emit_tex(kLogicOpUnit, co, 2, 0, nullptr, true, r);
            src[c] = r[0];
        }
        (void)cbuf;
    }

    SVal blend_factor_value(uint32_t f, const SVal* src, const SVal* dst, const SVal* bconst, uint32_t chan) {
        using BF = abi::PipeBlendFactor;
        switch (BF(f)) {
        case BF::kOne: return cstf(1.0f);
        case BF::kSrcColor: return src[chan];
        case BF::kDstColor: return dst[chan];
        case BF::kSrcAlpha: return src[3];
        case BF::kDstAlpha: return dst[3];
        case BF::kConstColor: return bconst[chan];
        case BF::kConstAlpha: return bconst[3];
        case BF::kSrcAlphaSaturate: return chan < 3 ? fminmax(false, src[3], fsub(cstf(1.0f), dst[3])) : cstf(1.0f);
        default: fail("unsupported blend factor"); return cstf(0.0f);
        }
    }

    // a factor and whether it is inverted (1 - f)
    static uint32_t factor_base(uint32_t f, bool* inv) {
        using BF = abi::PipeBlendFactor;
        *inv = false;
        switch (BF(f)) {
        case BF::kZero: *inv = true; return uint32_t(BF::kOne);
        case BF::kOneMinusSrcColor: *inv = true; return uint32_t(BF::kSrcColor);
        case BF::kOneMinusDstColor: *inv = true; return uint32_t(BF::kDstColor);
        case BF::kOneMinusSrcAlpha: *inv = true; return uint32_t(BF::kSrcAlpha);
        case BF::kOneMinusDstAlpha: *inv = true; return uint32_t(BF::kDstAlpha);
        case BF::kOneMinusConstColor: *inv = true; return uint32_t(BF::kConstColor);
        case BF::kOneMinusConstAlpha: *inv = true; return uint32_t(BF::kConstAlpha);
        case BF::kOneMinusSrc1Color: *inv = true; return uint32_t(BF::kSrc1Color);
        case BF::kOneMinusSrc1Alpha: *inv = true; return uint32_t(BF::kSrc1Alpha);
        default: return f;
        }
    }

    static bool factor_uses_dest(uint32_t f) {
        bool inv;
        uint32_t b = factor_base(f, &inv);
        using BF = abi::PipeBlendFactor;
        return b == uint32_t(BF::kDstColor) || b == uint32_t(BF::kDstAlpha) || b == uint32_t(BF::kSrcAlphaSaturate);
    }
    static bool channel_uses_dest(uint32_t eq, uint32_t srcf, uint32_t dstf) {
        using BE = abi::PipeBlendEq;
        if (BE(eq) == BE::kMin || BE(eq) == BE::kMax) return true;
        if (dstf != uint32_t(abi::PipeBlendFactor::kZero)) return true;
        return factor_uses_dest(srcf);
    }

    SVal fsat_to_format(const SVal& x, abi::PipeFmt f) {
        uint8_t kind = gpu::pipe::fmt_info(f).kind;
        if (kind == gpu::pipe::kUnorm) return fsat(x);
        if (kind == gpu::pipe::kSnorm) return fminmax(false, fminmax(true, x, cstf(-1.0f)), cstf(1.0f));
        return x;
    }

    // nir_color_blend: inputs clamped to the format, factors per channel, DST_ALPHA 1 without alpha
    void blend(const Rt& rt, SVal* src, const SVal* dst_in) {
        abi::PipeFmt f = rt.fmt;
        const auto& fi = gpu::pipe::fmt_info(f);
        SVal bconst[4], dst[4];
        for (uint32_t c = 0; c < 4; ++c) {
            bconst[c] = fsat_to_format(sval(driver_const(ConstType::kBlendColor, c), Ty::kF), f);
            src[c] = fsat_to_format(src[c], f);
            dst[c] = c < fi.comps ? dst_in[c] : c == 3 ? cstf(1.0f) : cstf(0.0f);
        }
        SVal s0[4] = {src[0], src[1], src[2], src[3]};
        for (uint32_t c = 0; c < 4 && !ctx.error; ++c) {
            uint32_t eq = c < 3 ? rt.eq_rgb : rt.eq_a, sf = c < 3 ? rt.src_rgb : rt.src_a, df = c < 3 ? rt.dst_rgb : rt.dst_a;
            SVal ps = s0[c], pd = dst[c];
            using BE = abi::PipeBlendEq;
            if (BE(eq) != BE::kMin && BE(eq) != BE::kMax) {
                bool inv;
                uint32_t b = factor_base(sf, &inv);
                SVal fv = blend_factor_value(b, s0, dst, bconst, c);
                ps = fmul(ps, inv ? fadd(fneg(fv), cstf(1.0f)) : fv);
                b = factor_base(df, &inv);
                fv = blend_factor_value(b, s0, dst, bconst, c);
                pd = fmul(pd, inv ? fadd(fneg(fv), cstf(1.0f)) : fv);
            }
            switch (BE(eq)) {
            case BE::kAdd: src[c] = fadd(ps, pd); break;
            case BE::kSubtract: src[c] = fsub(ps, pd); break;
            case BE::kReverseSubtract: src[c] = fsub(pd, ps); break;
            case BE::kMin: src[c] = fminmax(false, ps, pd); break;
            case BE::kMax: src[c] = fminmax(true, ps, pd); break;
            }
        }
    }

    Instr* store_instr(uint32_t cbuf) {
        if (!ctx.store[cbuf]) {
            ctx.store[cbuf] = instr_create(ctx, InstrType::kStore);
            ctx.store[cbuf]->store.cbuf = cbuf;
        }
        return ctx.store[cbuf];
    }

    // destination pixel, loaded as fx10 lanes in DW order, by colour channel
    void dest(uint32_t cbuf, SVal* dst) {
        Instr* load = fbload(ctx, cbuf);
        for (uint32_t i = 0; i < 4; ++i) dst[i] = sval(src_value(load->fbload.dst[key.rt[cbuf].swizzle[i] & 3]), Ty::kF);
    }

    void store_color(uint32_t cbuf, SVal* v, uint8_t mask) {
        const Rt& rt = key.rt[cbuf];
        abi::PipeFmt fmt = rt.fmt;
        bool needed = fmt != abi::PipeFmt::kNone && (rt.blend || rt.colormask != 0xf);
        bool lop = key.logicop && fmt != abi::PipeFmt::kNone && fmt_8bit_unorm(fmt);
        uint8_t colormask = fmt == abi::PipeFmt::kNone ? 0xf : rt.colormask;
        if (key.logicop) needed = fmt != abi::PipeFmt::kNone && rt.colormask != 0xf;

        if (needed || lop) {
            // disabled colour buffers and NOOP store nothing
            if (colormask == 0 || (lop && abi::PipeLogicOp(key.logicop_func) == abi::PipeLogicOp::kNoop)) return;
            SVal dst[4];
            bool blending = !key.logicop && rt.blend && !gpu::pipe::fmt_is_integer(fmt) &&
                            !(rt.eq_rgb == 0 && rt.eq_a == 0 && rt.src_rgb == uint8_t(abi::PipeBlendFactor::kOne) &&
                              rt.src_a == uint8_t(abi::PipeBlendFactor::kOne) && rt.dst_rgb == 0 && rt.dst_a == 0);
            bool need_dst = lop || colormask != 0xf ||
                            (blending && (channel_uses_dest(rt.eq_rgb, rt.src_rgb, rt.dst_rgb) ||
                                          channel_uses_dest(rt.eq_a, rt.src_a, rt.dst_a)));
            if (need_dst) dest(cbuf, dst);
            else
                for (uint32_t c = 0; c < 4; ++c) dst[c] = cstf(0.0f);
            for (uint32_t c = 0; c < 4; ++c)
                if (!(mask >> c & 1)) v[c] = cstf(0.0f);
            if (lop) logicop(cbuf, v, dst);
            else if (blending) blend(rt, v, dst);
            for (uint32_t c = 0; c < 4; ++c)
                if (!(colormask >> c & 1)) v[c] = dst[c];
            uint32_t comps = gpu::pipe::fmt_info(fmt).comps;
            mask = uint8_t((1u << comps) - 1);
        }

        Instr* store = store_instr(cbuf);
        const uint8_t* swz = rt.swizzle;
        for (uint32_t chan = 0; chan < 4 && !ctx.error; ++chan) {
            if (!(mask >> chan & 1)) continue;
            uint32_t lane = swz[chan] & 3;
            bool first = true;
            // luminance lanes take the first channel mapped to them (R)
            for (uint32_t c = 0; c < chan; ++c) first &= (swz[c] & 3) != lane;
            if (first) store->store.lane[lane] = mov(ctx, mat(v[chan], Ty::kF), false, kFx10).value;
        }
    }

    // gl_FragDepth as the depth fetch delivers it: the 20 bit depth's high and low 10 bits as fx10 halves,
    // raw / 256 with raw >= 512 negative, stored as l, h, l, h of r2/r3 (hardware probe)
    SVal fx10_raw(const SVal& raw) { return fsub(fmul(raw, cstf(1.0f / 256)), fmul(b2f(sge(raw, cstf(512.0f))), cstf(4.0f))); }

    void store_depth(const SVal& zv) {
        uint32_t cbuf = ctx.nr_cbufs;
        ctx.nr_stores = ctx.nr_cbufs + 1;
        ctx.prog->late_depth = true;
        // 1048575 has no fp20 form (13 bit mantissa): the halves are clamped to 1023 each, not z, else 1.0 stores 0
        SVal d = fsat(zv);
        SVal h = fminmax(false, ffloor(fmul(d, cstf(1024.0f))), cstf(1023.0f));
        SVal l = fminmax(false, ffloor(ffma(h, cstf(-1024.0f), fmul(d, cstf(1048576.0f)))), cstf(1023.0f));
        SVal hv = fx10_raw(h), lv = fx10_raw(l);
        Instr* store = store_instr(cbuf);
        SVal lanes[4] = {lv, hv, lv, hv};
        for (uint32_t i = 0; i < 4; ++i) store->store.lane[i] = mov(ctx, mat(lanes[i], Ty::kF), false, kFx10).value;
    }

    // ---- instructions ----

    bool alu_op(const sh::Inst& in) {
        const sh::OpInfo& oi = sh::op_info(in.op);
        bool fmods = oi.cls == sh::OpClass::kF || oi.cls == sh::OpClass::kAny;
        SVal res[4];
        uint8_t mask = in.dst.mask;
        auto src = [&](uint32_t i, uint32_t c) { return fetch(in.src[i], c, fmods); };

        if (in.op == Op::kDp2 || in.op == Op::kDp3 || in.op == Op::kDp4) {
            uint32_t n = in.op == Op::kDp2 ? 2 : in.op == Op::kDp3 ? 3 : 4;
            SVal a[4], b[4];
            for (uint32_t i = 0; i < n; ++i) a[i] = src(0, i), b[i] = src(1, i);
            SVal d = dot(n, a, b);
            if (in.dst.sat) d = fsat(d);
            for (uint32_t c = 0; c < 4; ++c) res[c] = d;
            store_dst(in.dst, res);
            return !ctx.error;
        }

        for (uint32_t c = 0; c < 4 && !ctx.error; ++c) {
            if (!(mask >> c & 1)) continue;
            SVal r;
            switch (in.op) {
            case Op::kMov: r = src(0, c); break;
            case Op::kSel: r = select(src(0, c), src(1, c), src(2, c)); break;
            case Op::kAdd: r = fadd(src(0, c), src(1, c)); break;
            case Op::kMul: r = fmul(src(0, c), src(1, c)); break;
            case Op::kMad: r = ffma(src(0, c), src(1, c), src(2, c)); break;
            case Op::kDiv: r = fmul(src(0, c), sfu(kSfuRcp, src(1, c))); break;
            case Op::kMin: r = fminmax(false, src(0, c), src(1, c)); break;
            case Op::kMax: r = fminmax(true, src(0, c), src(1, c)); break;
            case Op::kRcp: r = sfu(kSfuRcp, src(0, c)); break;
            case Op::kRsq: r = sfu(kSfuRsq, src(0, c)); break;
            case Op::kSqrt: r = sfu(kSfuSqrt, src(0, c)); break;
            case Op::kExp2: r = sfu(kSfuEx2, src(0, c)); break;
            case Op::kLog2: r = sfu(kSfuLg2, src(0, c)); break;
            case Op::kPow: r = fpow(src(0, c), src(1, c)); break;
            case Op::kSin: r = sincos(src(0, c), 0.5f); break;
            case Op::kCos: r = sincos(src(0, c), 0.75f); break;
            case Op::kFloor: r = ffloor(src(0, c)); break;
            case Op::kCeil: r = fneg(ffloor(fneg(src(0, c)))); break;
            case Op::kFract: r = sfu(kSfuFrc, src(0, c)); break;
            case Op::kTrunc: r = ftrunc(src(0, c)); break;
            case Op::kRound: r = fround(src(0, c)); break;
            case Op::kSign: r = fsign(src(0, c)); break;
            case Op::kDdx: r = derivative(src(0, c), false); break;
            case Op::kDdy: r = derivative(src(0, c), true); break;
            case Op::kSlt: r = slt(src(0, c), src(1, c)); break;
            case Op::kSle: r = sge(src(1, c), src(0, c)); break;
            case Op::kSeq: r = seq(src(0, c), src(1, c)); break;
            case Op::kSne: r = sne(src(0, c), src(1, c)); break;
            case Op::kSge: r = sge(src(0, c), src(1, c)); break;
            case Op::kSgt: r = slt(src(1, c), src(0, c)); break;
            case Op::kInterpC: r = src(0, c); break; // no centroid interpolation: at the pixel centre
            default: r = int_op(in, c); break;
            }
            // results of float ops are floats; integer op results are tagged there
            if (is_c(r) && r.ty == Ty::kAny && oi.cls == sh::OpClass::kF) r.ty = Ty::kF;
            if (in.dst.sat && in.op != Op::kSlt && in.op != Op::kSle && in.op != Op::kSeq && in.op != Op::kSne &&
                in.op != Op::kSge && in.op != Op::kSgt && (oi.cls == sh::OpClass::kF || oi.cls == sh::OpClass::kAny))
                r = fsat(as_float(r));
            res[c] = r;
        }
        store_dst(in.dst, res);
        return !ctx.error;
    }

    SVal ival(const SVal& v, Ty t) {
        if (is_c(v)) return cst(v.bits, t);
        return v;
    }

    // Integers are floats on the fragment unit (no_integers): the value, not the bits (lower_int_to_float)
    SVal int_op(const sh::Inst& in, uint32_t c) {
        Ty t = in.op == Op::kUMin || in.op == Op::kUMax || in.op == Op::kUDiv || in.op == Op::kULt || in.op == Op::kUGe ||
                       in.op == Op::kU2F
                   ? Ty::kU
                   : Ty::kI;
        SVal a = fetch(in.src[0], c, false), b = fetch(in.src[1], c, false);
        auto icst = [&](int64_t x) { return cst(uint32_t(x), Ty::kI); };
        bool cc = is_c(a) && (sh::op_info(in.op).srcs < 2 || is_c(b));
        int32_t ia = int32_t(a.bits), ib = int32_t(b.bits);
        // the value as a float for the float builders, the result tagged as integer again
        auto fl = [&](const SVal& v) {
            if (is_c(v)) return cstf(const_value(v, t));
            if (v.kind == Kind::kUni || v.ty == Ty::kB) return sval(mat(v, t), Ty::kF);
            SVal r = v;
            if (r.ty == Ty::kI || r.ty == Ty::kU) r.ty = Ty::kF, r.cmp = {};
            return r;
        };
        auto tag = [&](SVal r, Ty ty) {
            if (r.kind == Kind::kVal) r.ty = ty;
            return r;
        };
        switch (in.op) {
        case Op::kIAdd: return cc ? icst(int64_t(ia) + ib) : tag(fadd(fl(a), fl(b)), Ty::kI);
        case Op::kISub: return cc ? icst(int64_t(ia) - ib) : tag(fsub(fl(a), fl(b)), Ty::kI);
        case Op::kIMul: return cc ? icst(int64_t(ia) * ib) : tag(fmul(fl(a), fl(b)), Ty::kI);
        case Op::kINeg: return cc ? icst(-int64_t(ia)) : tag(fneg(fl(a)), Ty::kI);
        case Op::kIAbs: return cc ? icst(ia < 0 ? -int64_t(ia) : ia) : tag(fabs(fl(a)), Ty::kI);
        case Op::kIMin: return cc ? icst(ia < ib ? ia : ib) : tag(fminmax(false, fl(a), fl(b)), Ty::kI);
        case Op::kIMax: return cc ? icst(ia > ib ? ia : ib) : tag(fminmax(true, fl(a), fl(b)), Ty::kI);
        case Op::kUMin: return cc ? cst(a.bits < b.bits ? a.bits : b.bits, Ty::kU) : tag(fminmax(false, fl(a), fl(b)), Ty::kU);
        case Op::kUMax: return cc ? cst(a.bits > b.bits ? a.bits : b.bits, Ty::kU) : tag(fminmax(true, fl(a), fl(b)), Ty::kU);
        case Op::kIDiv:
            if (cc) return icst(ib ? ia / ib : 0);
            return tag(idiv(fl(a), fl(b)), Ty::kI);
        case Op::kUDiv:
            if (cc) return cst(b.bits ? a.bits / b.bits : 0, Ty::kU);
            return tag(idiv(fl(a), fl(b)), Ty::kU);
        case Op::kILt: return slt(ival(a, Ty::kI), ival(b, Ty::kI), Ty::kI);
        case Op::kIGe: return sge(ival(a, Ty::kI), ival(b, Ty::kI), Ty::kI);
        case Op::kIEq: return seq(ival(a, Ty::kI), ival(b, Ty::kI), Ty::kI);
        case Op::kINe: return sne(ival(a, Ty::kI), ival(b, Ty::kI), Ty::kI);
        case Op::kULt: return slt(ival(a, Ty::kU), ival(b, Ty::kU), Ty::kU);
        case Op::kUGe: return sge(ival(a, Ty::kU), ival(b, Ty::kU), Ty::kU);
        case Op::kI2F:
        case Op::kU2F:
            if (is_c(a)) return cstf(const_value(a, t));
            return tag(fl(ival(a, t)), Ty::kF);
        case Op::kF2I:
        case Op::kF2U: {
            if (is_c(a)) {
                float f = const_value(a, Ty::kF);
                if (in.op == Op::kF2U) return cst(f <= 0.0f || fm::isnan(f) ? 0u : f >= 4294967040.0f ? ~0u : uint32_t(f), Ty::kU);
                return icst(fm::isnan(f) ? 0 : f <= -2147483648.0f ? INT32_MIN : f >= 2147483520.0f ? INT32_MAX : int32_t(f));
            }
            return tag(ftrunc(as_float(a)), in.op == Op::kF2U ? Ty::kU : Ty::kI);
        }
        case Op::kAnd:
        case Op::kOr:
        case Op::kXor: return bit_op(in.op, a, b);
        case Op::kNot:
            if (is_c(a)) return cst(~a.bits, Ty::kAny);
            if (a.kind == Kind::kVal && a.ty == Ty::kB) return bnot(a);
            if (a.kind == Kind::kVal && (a.ty == Ty::kI || a.ty == Ty::kU)) return tag(fsub(fneg(fl(a)), cstf(1.0f)), a.ty); // ~x = -x - 1
            fail("unsupported fragment shader bit operation");
            return cstf(0.0f);
        default:
            fail("unsupported fragment shader operation");
            return cstf(0.0f);
        }
    }

    // bit operations on booleans and the float sign patterns the GLSL front end emits
    SVal bit_op(Op op, const SVal& a, const SVal& b) {
        if (is_c(a) && is_c(b))
            return cst(op == Op::kAnd ? a.bits & b.bits : op == Op::kOr ? a.bits | b.bits : a.bits ^ b.bits, Ty::kAny);
        bool ba = a.kind == Kind::kVal && a.ty == Ty::kB, bb = b.kind == Kind::kVal && b.ty == Ty::kB;
        for (uint32_t k = 0; k < 2; ++k) {
            const SVal &x = k ? b : a, &c = k ? a : b;
            bool bx = k ? bb : ba;
            if (!is_c(c)) continue;
            if (bx) {
                // a boolean masks a constant: b ? c : 0 (bool to float 1.0, to int 1, ...)
                if (op == Op::kAnd) {
                    if (c.bits == ~0u) return x;
                    if (!c.bits) return cst(0, Ty::kAny);
                    SVal v = c;
                    v.ty = c.bits == 1 ? Ty::kI : c.bits == fm::bits(1.0f) ? Ty::kF : Ty::kAny;
                    if (v.ty == Ty::kAny) break;
                    SVal r = sval(mat(x, Ty::kB), v.ty);
                    return v.ty == Ty::kF || c.bits == 1 ? r : fmul(r, cstf(const_value(v, v.ty)));
                }
                if (op == Op::kOr) return c.bits ? (c.bits == ~0u ? cstb(true) : select(x, cst(~0u, Ty::kAny), c)) : x;
                if (op == Op::kXor && c.bits == ~0u) return bnot(x);
                if (op == Op::kXor && !c.bits) return x;
            } else if (x.kind == Kind::kVal && x.ty == Ty::kF) {
                if (op == Op::kAnd && c.bits == 0x7fffffffu) return fabs(x);
                if (op == Op::kXor && c.bits == 0x80000000u) return fneg(x);
                if (op == Op::kOr && c.bits == 0x80000000u) return fneg(fabs(x));
            }
        }
        if (ba && bb) return op == Op::kAnd ? band(a, b) : op == Op::kOr ? bor(a, b) : sne(a, b, Ty::kB);
        // a boolean selects the other operand (b & x, b | x with b 0 or ~0)
        if ((ba || bb) && op != Op::kXor) {
            const SVal &bo = ba ? a : b, &x = ba ? b : a;
            return op == Op::kAnd ? select(bo, x, cst(0, Ty::kAny)) : select(bo, cst(~0u, Ty::kAny), x);
        }
        fail("unsupported fragment shader bit operation");
        return cstf(0.0f);
    }

    bool prepare() {
        out_base = m.temps * 4;
        ctl_base = out_base + uint32_t(m.outputs.size()) * 4;
        nslots = ctl_base;
        if (!regs.resize(nslots) || !logged.resize(nslots) || !written.resize(m.outputs.size()) || !match.resize(m.code.size()))
            return fail(kMemoryMsg);
        for (uint32_t i = 0; i < nslots; ++i) regs[i] = cst(0, Ty::kAny);
        // structure: each If, Else and Loop knows where it ends
        Vec<uint32_t> stack;
        for (uint32_t pc = 0; pc < m.code.size(); ++pc) {
            Op op = m.code[pc].op;
            if (op == Op::kIf || op == Op::kLoop) {
                if (!stack.push(pc)) return fail(kMemoryMsg);
            } else if (op == Op::kElse) {
                if (stack.empty() || m.code[stack[stack.size() - 1]].op != Op::kIf) return fail("fragment shader control flow malformed");
                match[stack[stack.size() - 1]] = pc;
                stack[stack.size() - 1] = pc;
            } else if (op == Op::kEndIf || op == Op::kEndLoop) {
                if (stack.empty()) return fail("fragment shader control flow malformed");
                match[stack[stack.size() - 1]] = pc;
                stack.pop();
            }
        }
        return stack.empty() || fail("fragment shader control flow malformed");
    }

    bool run() {
        uint32_t pc = 0, n = uint32_t(m.code.size());
        while (pc < n && !ctx.error) {
            if (ctx.num_instrs > kMaxInstrs) return fail("fragment shader too long after unrolling");
            const sh::Inst& in = m.code[pc];
            switch (in.op) {
            case Op::kIf: {
                SVal e = exec();
                SVal c = truth(fetch(in.src[0], 0, false));
                if (is_c(e) && !e.bits) c = cstb(false);
                if (is_c(c)) {
                    if (c.bits) {
                        IfFrame f{};
                        f.is_static = true;
                        if (!ifs.push(f)) return fail(kMemoryMsg);
                        pc++;
                    } else {
                        uint32_t to = match[pc];
                        if (m.code[to].op == Op::kElse) {
                            IfFrame f{};
                            f.is_static = true, f.in_else = true;
                            if (!ifs.push(f)) return fail(kMemoryMsg);
                        }
                        pc = to + 1;
                    }
                } else {
                    begin_if(c);
                    pc++;
                }
                continue;
            }
            case Op::kElse: {
                IfFrame& f = ifs[ifs.size() - 1];
                if (f.is_static) {
                    // the true branch ran: skip the else branch
                    ifs.pop();
                    pc = match[pc] + 1;
                    continue;
                }
                to_else(f);
                pc++;
                continue;
            }
            case Op::kEndIf:
                if (ifs[ifs.size() - 1].is_static) ifs.pop();
                else end_if();
                pc++;
                continue;
            case Op::kLoop: {
                SVal e = exec();
                if (is_c(e) && !e.bits) {
                    pc = match[pc] + 1;
                    continue;
                }
                LoopFrame f{pc, 0, uint32_t(path.size()), cstb(true), cstb(true), false, false};
                if (!loops.push(f) || !loop_left.resize(loops.size() * ctl_base) || !loop_cont.resize(loops.size() * ctl_base))
                    return fail(kMemoryMsg);
                pc++;
                continue;
            }
            case Op::kEndLoop: {
                LoopFrame& f = loops[loops.size() - 1];
                SVal* base = &loop_left[(loops.size() - 1) * ctl_base];
                SVal* cbase = &loop_cont[(loops.size() - 1) * ctl_base];
                // lanes that continued rejoin for the next iteration
                if (f.cont) {
                    SVal c = minus(f.running, f.active);
                    for (uint32_t i = 0; i < ctl_base && !ctx.error; ++i) set_slot(i, select(c, cbase[i], regs[i]));
                    f.cont = false;
                }
                f.active = f.running;
                if (is_c(f.running) && !f.running.bits) {
                    // all lanes left: the registers they had at their break
                    if (f.left)
                        for (uint32_t i = 0; i < ctl_base; ++i) set_slot(i, base[i]);
                    loops.pop();
                    pc++;
                    continue;
                }
                if (++f.iter >= kMaxUnroll) return fail("fragment shader loop without a known trip count");
                pc = f.start + 1;
                continue;
            }
            case Op::kBreak:
            case Op::kCont:
            case Op::kRet: {
                SVal e = exec();
                if (is_c(e) && !e.bits) {
                    pc++;
                    continue;
                }
                // the lane masks are not journaled: with the if conditions in them they hold in both branches
                if (in.op == Op::kRet) {
                    if (!ret_left.resize(m.outputs.size() * 4)) return fail(kMemoryMsg);
                    uint32_t n = uint32_t(loops.size());
                    Vec<SVal> r;
                    if (!r.resize(n + 1)) return fail(kMemoryMsg);
                    for (uint32_t k = 0; k <= n; ++k) r[k] = leave_cond(k);
                    capture(r[n], ret_left.data(), ret_valid, out_base, ctl_base);
                    for (uint32_t k = 0; k < n; ++k) {
                        loops[k].running = minus(loops[k].running, r[k]);
                        loops[k].active = minus(loops[k].active, r[k]);
                    }
                    fn_running = minus(fn_running, r[n]);
                } else {
                    if (loops.empty()) return fail("fragment shader control flow malformed");
                    uint32_t k = uint32_t(loops.size() - 1);
                    LoopFrame& f = loops[k];
                    SVal r = leave_cond(k);
                    if (in.op == Op::kBreak) {
                        capture(r, &loop_left[k * ctl_base], f.left, 0, ctl_base);
                        f.running = minus(f.running, r);
                    } else {
                        capture(r, &loop_cont[k * ctl_base], f.cont, 0, ctl_base);
                    }
                    f.active = minus(f.active, r);
                }
                pc++;
                continue;
            }
            default: break;
            }

            // nothing runs in lanes that all left: discard their work
            SVal e = exec();
            if (is_c(e) && !e.bits) {
                pc++;
                continue;
            }
            const sh::OpInfo& oi = sh::op_info(in.op);
            switch (in.op) {
            case Op::kNop:
            case Op::kOrder: break;
            case Op::kKill: kill(in.src[0].file == sh::File::kNone ? cstb(true) : fetch(in.src[0], 0, false)); break;
            default:
                if (oi.cls == sh::OpClass::kTex) {
                    SVal res[4];
                    if (!tex_op(in, res)) return false;
                    store_dst(in.dst, res);
                } else if (oi.cls == sh::OpClass::kF || oi.cls == sh::OpClass::kAny || oi.cls == sh::OpClass::kI) {
                    if (in.op == Op::kInterpS || in.op == Op::kInterpO || in.op == Op::kVoteAny)
                        return fail("unsupported fragment shader operation");
                    if (!alu_op(in)) return false;
                } else {
                    return fail("unsupported fragment shader operation");
                }
                break;
            }
            pc++;
        }
        return !ctx.error;
    }

    // user clip planes: discard on a negative interpolated clip distance (nir_lower_clip_fs)
    void clip_planes() {
        SVal cond = cstb(false);
        for (uint32_t p = 0; p < 8; ++p)
            if (key.ucp_enables >> p & 1) cond = bor(cond, slt(input(semantic(sh::Sem::kClipDist, p / 4), p % 4, false), cstf(0.0f)));
        if (!is_c(cond)) kill(cond);
    }

    // smooth points: alpha times the coverage from the point coordinate (nir_lower_point_smooth)
    void point_smooth(SVal* color) {
        SVal x = input(semantic(sh::Sem::kPointCoord, 0), 0, false), y = input(semantic(sh::Sem::kPointCoord, 0), 1, false);
        SVal size = sfu(kSfuRcp, derivative(x, false));
        SVal radius = fmul(size, cstf(0.5f));
        SVal d[2] = {fsub(x, cstf(0.5f)), fsub(y, cstf(0.5f))};
        SVal dist = fmul(sfu(kSfuSqrt, dot(2, d, d)), size);
        SVal coverage = fsat(fsub(radius, dist));
        kill(seq(coverage, cstf(0.0f)));
        color[3] = fmul(color[3], coverage);
    }

    // smooth lines as quads (grate_draw_fallback.c aaline_quad): the varying holds (across, half width, along,
    // half length) of the quad's pixel, the coverage is sat(hw - |across|) min(sat(hl - |along|), 2 hl - 1)
    void aaline(SVal* color) {
        const uint32_t s = semantic(sh::Sem::kGeneric, uint32_t(key.aaline));
        SVal g[4];
        for (uint32_t k = 0; k < 4; ++k) g[k] = input(s, k, false);
        SVal across = fsat(fsub(g[1], fabs(g[0]))), along = fsat(fsub(g[3], fabs(g[2])));
        SVal len = fsub(fmul(g[3], cstf(2.0f)), cstf(1.0f));
        color[3] = fmul(color[3], fmul(across, fminmax(false, along, len)));
    }

    bool outputs() {
        // returned lanes keep the outputs they had at their return
        if (ret_valid)
            for (uint32_t i = out_base; i < ctl_base && !ctx.error; ++i)
                regs[i] = select(fn_running, regs[i], ret_left[i - out_base]);
        int32_t color_out[kMaxRts], depth_out = -1;
        for (uint32_t c = 0; c < kMaxRts; ++c) color_out[c] = -1;
        for (uint32_t o = 0; o < m.outputs.size(); ++o) {
            const sh::Io& io = m.outputs[o];
            if (io.sem == sh::Sem::kColor && io.index < kMaxRts) color_out[io.index] = int32_t(o);
            else if (io.sem == sh::Sem::kDepth) depth_out = int32_t(o);
            else if (written[o]) return fail("unsupported fragment shader output");
        }
        for (uint32_t c = 0; c < ctx.nr_cbufs && !ctx.error; ++c) {
            int32_t o = m.color0_all ? color_out[0] : color_out[c];
            if (o < 0 || !written[o]) continue;
            SVal v[4];
            uint8_t mask = 0;
            for (uint32_t k = 0; k < 4; ++k) v[k] = regs[out_base + uint32_t(o) * 4 + k];
            mask = m.outputs[o].mask;
            if (key.point_smooth) {
                if (!(mask & 8)) v[3] = cstf(1.0f);
                mask |= 8;
                point_smooth(v);
            }
            if (key.aaline >= 0) {
                if (!(mask & 8)) v[3] = cstf(1.0f);
                mask |= 8;
                aaline(v);
            }
            store_color(c, v, mask);
        }
        if (depth_out >= 0 && written[depth_out]) store_depth(regs[out_base + uint32_t(depth_out) * 4]);
        return !ctx.error;
    }
};

// dead code: results no store, kill or other live instruction reads
void dce(Ctx& ctx) {
    Vec<uint8_t> live;
    Vec<Instr*> work;
    if (!live.resize(ctx.num_instrs)) return void(error(ctx, kMemoryMsg));
    auto mark = [&](Value* v) {
        if (v && v->def && !live[v->def->index]) {
            live[v->def->index] = 1;
            (void)work.push(v->def);
        }
    };
    for (Instr* i = ctx.instrs.first; i; i = i->next)
        if (i->type == InstrType::kStore || (i->type == InstrType::kAlu && i->alu.kill)) {
            live[i->index] = 1;
            (void)work.push(i);
        }
    while (!work.empty()) {
        Instr* i = work[work.size() - 1];
        work.pop();
        switch (i->type) {
        case InstrType::kSfu: mark(i->sfu.src); break;
        case InstrType::kTex:
            for (uint32_t k = 0; k < 3; ++k) mark(i->tex.coord[k]);
            mark(i->tex.bias);
            break;
        case InstrType::kAlu:
            for (uint32_t t = 0; t < i->alu.num_terms; ++t) {
                if (i->alu.term[t].a.kind == SrcKind::kValue || i->alu.term[t].a.kind == SrcKind::kQuad) mark(i->alu.term[t].a.value);
                if (i->alu.term[t].b.kind == SrcKind::kValue || i->alu.term[t].b.kind == SrcKind::kQuad) mark(i->alu.term[t].b.value);
            }
            break;
        case InstrType::kStore:
            for (uint32_t l = 0; l < 4; ++l) mark(i->store.lane[l]);
            break;
        default: break;
        }
    }
    if (work.failed()) return void(error(ctx, kMemoryMsg));
    ctx.prog->samplers_used = 0;
    bool quad = false;
    for (Instr *i = ctx.instrs.first, *next; i; i = next) {
        next = i->next;
        if (!live[i->index]) {
            ctx.instrs.remove(i);
            continue;
        }
        if (i->type == InstrType::kTex) ctx.prog->samplers_used |= uint16_t(1u << i->tex.sampler);
        if (i->type == InstrType::kAlu && i->alu.quad_write) quad = true;
    }
    for (uint32_t c = 0; c < kMaxRts; ++c)
        if (ctx.fbload[c] && !live[ctx.fbload[c]->index]) ctx.fbload[c] = nullptr;
    if (ctx.zfetch && !live[ctx.zfetch->index]) ctx.zfetch = nullptr;
    if (ctx.zfetch) ctx.prog->zfetch = true;
    ctx.uses_quad = quad;
}

} // namespace

bool from_ir(Ctx& ctx, const gpu::shader::Module& m) {
    if (m.stage != sh::Stage::kFragment) return error(ctx, "not a fragment shader");
    ctx.nr_cbufs = ctx.key->nr_cbufs < 1 ? 1 : ctx.key->nr_cbufs > kMaxRts ? kMaxRts : ctx.key->nr_cbufs;
    ctx.nr_stores = ctx.nr_cbufs;

    Front f(ctx, m);
    if (!f.prepare()) return false;
    if (ctx.key->ucp_enables) f.clip_planes();
    if (!f.run() || !f.outputs()) return false;
    dce(ctx);
    if (ctx.error) return false;
    return finish(ctx);
}

} // namespace fb::tegra::fp::gfp
