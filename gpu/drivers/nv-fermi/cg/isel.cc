// SM20 instruction selection: shader IR to pre-encoded Fermi instructions on virtual registers
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/nv-fermi/cg/lir.h"

namespace fb::nvf::cg {
namespace {

using gpu::shader::File;
using gpu::shader::Inst;
using gpu::shader::Interp;
using gpu::shader::Io;
using gpu::shader::kNoRel;
using gpu::shader::Module;
using gpu::shader::Op;
using gpu::shader::op_info;
using gpu::shader::OpClass;
using gpu::shader::Sem;
using gpu::shader::Stage;
using gpu::shader::swz_comp;
using gpu::shader::TempArray;
using gpu::shader::TexTarget;

enum VKind : uint8_t { kVReg, kZero, kImm, kCb };

// Instruction operand: virtual register (tuple component), zero, 32-bit immediate or c[bank][offset]
struct Val {
    uint8_t k = kZero;
    uint8_t sub = 0;
    uint8_t bank = 0;
    bool neg = false, abs = false; // pending float modifiers
    uint32_t v = 0;
};

Val vr(uint32_t v, uint8_t sub = 0) {
    Val x;
    x.k = kVReg, x.v = v, x.sub = sub;
    return x;
}
Val imm(uint32_t bits) {
    Val x;
    x.k = bits ? kImm : kZero, x.v = bits;
    return x;
}
Val cbv(uint8_t bank, uint32_t off) {
    Val x;
    x.k = kCb, x.bank = bank, x.v = off;
    return x;
}
constexpr Val kZ{};
constexpr Reg kPh{0}; // placeholder for a register slot

constexpr uint32_t f2u(float f) { return __builtin_bit_cast(uint32_t, f); }
constexpr Mod kF = Mod::kFtz; // Mesa sets ftz on F32 arithmetic, compares and conversions of graphics shaders

struct TexInfo {
    uint8_t nc;
    bool array, cube, shadow;
    TexHwDim dim;
};

TexInfo tex_info(TexTarget t) {
    switch (t) {
    case TexTarget::k1D: case TexTarget::kBuffer: return {1, false, false, false, TexHwDim::k1d};
    case TexTarget::k2D:
    case TexTarget::kRect: return {2, false, false, false, TexHwDim::k2d};
    case TexTarget::k3D: return {3, false, false, false, TexHwDim::k3d};
    case TexTarget::kCube: return {3, false, true, false, TexHwDim::kCube};
    case TexTarget::k1DArray: return {1, true, false, false, TexHwDim::k1dArray};
    case TexTarget::k2DMS: return {2, false, false, false, TexHwDim::k2d};
    case TexTarget::k2DArray: case TexTarget::k2DMSArray: return {2, true, false, false, TexHwDim::k2dArray};
    case TexTarget::kCubeArray: return {3, true, true, false, TexHwDim::kCubeArray};
    case TexTarget::kShadow1D: return {1, false, false, true, TexHwDim::k1d};
    case TexTarget::kShadow2D: return {2, false, false, true, TexHwDim::k2d};
    case TexTarget::kShadowCube: return {3, false, true, true, TexHwDim::kCube};
    case TexTarget::kShadow2DArray: return {2, true, false, true, TexHwDim::k2dArray};
    case TexTarget::kShadow1DArray: return {1, true, false, true, TexHwDim::k1dArray};
    case TexTarget::kShadowRect: return {2, false, false, true, TexHwDim::k2d};
    case TexTarget::kShadowCubeArray: return {3, true, true, true, TexHwDim::kCubeArray};
    }
    return {2, false, false, false, TexHwDim::k2d};
}

// Components of source s read by an instruction, before swizzling
uint8_t logical_read(const Inst& in, int s) {
    const uint8_t n = op_info(in.op).srcs;
    if (s >= n || in.src[s].file == File::kNone) return 0;
    switch (in.op) {
    case Op::kIf:
    case Op::kKill: return 1;
    case Op::kDp2: return 0x3;
    case Op::kDp3: return 0x7;
    case Op::kDp4: return 0xf;
    case Op::kLdG: case Op::kLdS: case Op::kAtomG: case Op::kAtomS: return 1;
    case Op::kStG: case Op::kStS: return s == 0 ? 1 : in.dst.mask;
    case Op::kLdImg: case Op::kStImg: case Op::kAtomImg: {
        if (s == 0) {
            const TexInfo t = tex_info(in.target);
            return static_cast<uint8_t>((1u << (t.nc + t.array)) - 1);
        }
        return in.op == Op::kStImg ? 0xf : 1;
    }
    default: break;
    }
    if (op_info(in.op).cls != OpClass::kTex) return in.dst.mask;
    const TexInfo t = tex_info(in.target);
    const unsigned crd = t.nc + t.array;
    switch (in.op) {
    case Op::kTxs: return 1;
    case Op::kTxf: return s == 0 ? static_cast<uint8_t>((1u << crd) - 1) : 1;
    case Op::kTxd: return static_cast<uint8_t>((1u << (s == 0 ? crd + t.shadow : t.nc)) - 1);
    case Op::kTxb:
    case Op::kTxl:
        if (s == 1) return 1;
        [[fallthrough]];
    default: return static_cast<uint8_t>(((1u << (crd + t.shadow)) - 1) | (in.op == Op::kTxp ? 8 : 0));
    }
}

uint8_t phys_read(const Inst& in, int s) {
    const uint8_t l = logical_read(in, s);
    uint8_t m = 0;
    for (uint8_t c = 0; c < 4; ++c)
        if (l & (1u << c)) m |= static_cast<uint8_t>(1u << swz_comp(in.src[s].swizzle, c));
    return m;
}

uint8_t popcount4(uint8_t m) { return static_cast<uint8_t>((m & 1) + ((m >> 1) & 1) + ((m >> 2) & 1) + ((m >> 3) & 1)); }

Cmp swap_cmp(Cmp c) {
    switch (c) {
    case Cmp::kLt: return Cmp::kGt;
    case Cmp::kGt: return Cmp::kLt;
    case Cmp::kLe: return Cmp::kGe;
    case Cmp::kGe: return Cmp::kLe;
    case Cmp::kLtu: return Cmp::kGtu;
    case Cmp::kGtu: return Cmp::kLtu;
    case Cmp::kLeu: return Cmp::kGeu;
    case Cmp::kGeu: return Cmp::kLeu;
    default: return c;
    }
}

class Isel {
public:
    Isel(const Module& m, const Sm20Options& o, Lir& L, Sm20Program& p, SphDesc& s) : m_(m), o_(o), L_(L), p_(p), sph_(s) {}
    const char* run();

private:
    const Module& m_;
    const Sm20Options& o_;
    Lir& L_;
    Sm20Program& p_;
    SphDesc& sph_;
    const char* err_ = nullptr;
    bool fp_ = false, cs_ = false, gs_ = false;
    // GP: output handle, emitted vertices when max_vertices may be exceeded, addresses of the input vertices
    bool gs_counted_ = false;
    uint32_t gs_h_ = kNoV, gs_cnt_ = kNoV, gs_vtx_[6] = {kNoV, kNoV, kNoV, kNoV, kNoV, kNoV};
    uint8_t gs_vtx_used_ = 0;
    uint8_t hw_unit(uint8_t u) const { return o_.unit_map && u < 32 ? o_.unit_map[u] : u; }

    Vec<uint32_t> tv_;       // IR temp component -> vreg
    Vec<int32_t> tarr_;      // IR temp -> local array index or -1
    Vec<uint32_t> abase_;    // local array byte base (per Module::arrays entry, ~0 if in registers)
    Vec<uint8_t> acomp_, ashift_; // per array: components used, log2 of the element stride in l[]
    Vec<uint32_t> inv_, outv_;
    Vec<uint8_t> in_read_, out_wr_;
    Vec<uint8_t> ssy_, pcnt_; // per instruction: IF uses SSY, LOOP needs PCNT
    Vec<uint32_t> fp_rank_;   // FP output -> colour register base or depth register
    uint32_t w_ = kNoV;       // FP perspective 1 / interpolated (1 / w)
    uint8_t pnext_ = 0;

    struct Cf {
        Op op;
        bool ssy, pcnt, has_else;
        uint32_t l_else, l_end, l_head;
    };
    Vec<Cf> cf_;

    bool fail(const char* e) {
        if (!err_) err_ = e;
        return false;
    }
    Pred pnew() {
        if (pnext_ >= 7) {
            fail("predicate registers exhausted");
            return P0;
        }
        return Pred{pnext_++};
    }

    // --- LIR emission ---
    static Ref ref(const Val& x) { return x.k == kVReg ? Ref{x.v, x.sub} : Ref{}; }
    static Reg R(const Val& x) { return x.k == kVReg ? kPh : RZ; }
    LInst& emit(Insn bits, const Val& d, const Val& a = kZ, const Val& b = kZ, const Val& c = kZ, uint8_t defs = 1) {
        if (bits == kBadInsn) fail("internal: unencodable instruction");
        LInst& i = L_.put(bits);
        const Val* v[kSlots] = {&d, &a, &b, &c};
        for (unsigned s = 0; s < kSlots; ++s) i.slot[s] = ref(*v[s]);
        i.defs = defs;
        return i;
    }
    LInst& emitp(Insn bits, Pred p, const Val& d, const Val& a = kZ, const Val& b = kZ, const Val& c = kZ) {
        return emit(with_pred(bits, p), d, a, b, c);
    }
    static Src srcB(const Val& x, bool flt) {
        switch (x.k) {
        case kVReg: return kPh;
        case kCb: return CBuf{x.bank, static_cast<uint16_t>(x.v)};
        case kImm: return flt ? Src(FImm{x.v}) : Src(IImm{x.v});
        default: return RZ;
        }
    }
    static bool okB(const Val& x, bool flt, bool limm) {
        if (x.k != kImm) return true;
        return limm || (flt ? !(x.v & 0xfff) : sm20::fits_i20(x.v));
    }

    // --- operands ---
    uint32_t temp_vreg(uint32_t t, uint8_t c) {
        uint32_t& v = tv_[t * 4 + c];
        if (v == kNoV) v = L_.vreg();
        return v;
    }
    void mov_to(const Val& d, const Val& s, uint8_t lanes = 0xf) {
        if (s.k == kImm) emit(mov(kPh, IImm{s.v}, lanes), d);
        else emit(mov(kPh, srcB(s, false), lanes), d, kZ, s);
    }
    // Value without float modifiers; folds immediates
    Val fmods(Val x) {
        if (!x.neg && !x.abs) return x;
        if (x.k == kZero || x.k == kImm) {
            uint32_t b = x.v;
            if (x.abs) b &= 0x7fffffffu;
            if (x.neg) b ^= 0x80000000u;
            return imm(b);
        }
        const bool n = x.neg, a = x.abs;
        x.neg = x.abs = false;
        if (x.k == kCb) {
            const uint32_t t = L_.vreg();
            mov_to(vr(t), x);
            x = vr(t);
        }
        const uint32_t t = L_.vreg();
        const LogicOp op = a && n ? LogicOp::kOr : a ? LogicOp::kAnd : LogicOp::kXor;
        emit(lop(kPh, op, kPh, IImm{a && !n ? 0x7fffffffu : 0x80000000u}), vr(t), x);
        return vr(t);
    }
    // Register or RZ operand; float modifiers applied when flt
    Val reg(Val x, bool flt) {
        if (flt) x = fmods(x);
        x.neg = x.abs = false;
        if (x.k == kVReg || x.k == kZero) return x;
        const uint32_t t = L_.vreg();
        mov_to(vr(t), x);
        return vr(t);
    }
    Val legalB(const Val& x, bool flt, bool limm) { return okB(x, flt, limm) ? x : reg(x, flt); }
    static Mod mods_a(const Val& x) { return (x.neg ? Mod::kNegA : Mod::kNone) | (x.abs ? Mod::kAbsA : Mod::kNone); }
    static Mod mods_b(const Val& x) { return (x.neg ? Mod::kNegB : Mod::kNone) | (x.abs ? Mod::kAbsB : Mod::kNone); }

    bool in_local(uint32_t t) const { return tarr_[t] >= 0; }
    Val read_temp(uint32_t t, uint8_t c) {
        if (in_local(t)) {
            const uint32_t d = L_.vreg();
            emit(ldl(kPh, RZ, local_off(t, c, false)), vr(d));
            return vr(d);
        }
        return vr(temp_vreg(t, c));
    }
    // Byte address register and bound predicate for a relatively indexed local array access
    Val rel_addr(uint32_t index, uint32_t rel, uint8_t rel_comp, Pred& p) {
        const TempArray& a = m_.arrays[static_cast<uint32_t>(tarr_[index])];
        const Val rv = read_temp(rel, rel_comp);
        Val idx = rv;
        if (index != a.first) {
            idx = vr(L_.vreg());
            emit(iadd(kPh, kPh, IImm{index - a.first}), idx, rv);
        }
        p = pnew();
        emit(isetp(p, Cmp::kLt, kPh, IImm{a.len}, false), kZ, idx);
        const Val ad = vr(L_.vreg());
        emit(shl(kPh, kPh, IImm{ashift_[static_cast<uint32_t>(tarr_[index])]}), ad, idx);
        return ad;
    }
    uint32_t local_off(uint32_t index, uint8_t c, bool rel) const {
        const int32_t ai = tarr_[index];
        const TempArray& a = m_.arrays[static_cast<uint32_t>(ai)];
        return abase_[static_cast<uint32_t>(ai)] + (rel ? 0 : (index - a.first) << ashift_[static_cast<uint32_t>(ai)]) + c * 4u;
    }

    Val src(const Inst& in, int s, uint8_t lc) {
        const auto& x = in.src[s];
        const uint8_t c = swz_comp(x.swizzle, lc);
        Val v;
        switch (x.file) {
        case File::kTemp:
            if (in_local(x.index)) {
                const uint32_t d = L_.vreg();
                if (x.rel != kNoRel) {
                    Pred p;
                    const Val ad = rel_addr(x.index, x.rel, x.rel_comp, p);
                    emit(mov(kPh, RZ), vr(d));
                    emitp(ldl(kPh, kPh, local_off(x.index, c, true)), p, vr(d), ad);
                } else {
                    emit(ldl(kPh, RZ, local_off(x.index, c, false)), vr(d));
                }
                v = vr(d);
            } else {
                v = vr(temp_vreg(x.index, c));
            }
            break;
        case File::kInput:
            if (gs_ && !gpu::shader::prim_input(m_.inputs[x.index].sem)) v = gs_input(x, c);
            else if (inv_[x.index * 4 + c] != kNoV) v = vr(inv_[x.index * 4 + c]);
            break;
        case File::kOutput: v = vr(outv_[x.index * 4 + c]); break;
        case File::kImm: v = imm(m_.imm[x.index * 4 + c]); break;
        case File::kConst: {
            const uint8_t bank = static_cast<uint8_t>(x.buf + 1);
            const uint32_t off = x.index * 16 + c * 4u;
            p_.cbuf_mask |= 1u << bank;
            if (x.rel == kNoRel) {
                v = cbv(bank, off);
            } else {
                const Val rv = read_temp(x.rel, x.rel_comp);
                const Val ad = vr(L_.vreg()), d = vr(L_.vreg());
                emit(shl(kPh, kPh, IImm{4}), ad, rv);
                emit(ldc(kPh, kPh, bank, static_cast<uint16_t>(off)), d, ad);
                v = d;
            }
            break;
        }
        default: break;
        }
        v.neg = x.neg, v.abs = x.abs;
        return v;
    }

    // --- destinations ---
    bool aliases(const Inst& in) const {
        const auto& d = in.dst;
        if (d.file != File::kTemp && d.file != File::kOutput) return false;
        for (const auto& s : in.src) {
            if (d.file == File::kTemp && s.rel != kNoRel &&
                (s.rel == d.index || (in_local(s.rel) && in_local(d.index) && tarr_[s.rel] == tarr_[d.index])))
                return true;
            if (s.file != d.file) continue;
            if (d.file == File::kOutput) {
                if (s.index == d.index) return true;
            } else if (s.index == d.index || (in_local(s.index) && in_local(d.index) && tarr_[s.index] == tarr_[d.index])) {
                return true;
            }
        }
        return false;
    }
    uint32_t res_vreg(const Inst& in, uint8_t c, bool alias) {
        const auto& d = in.dst;
        if (!alias && d.rel == kNoRel) {
            if (d.file == File::kTemp && !in_local(d.index)) return temp_vreg(d.index, c);
            if (d.file == File::kOutput) return outv_[d.index * 4 + c];
        }
        return L_.vreg();
    }
    void commit(const Inst& in, uint8_t c, uint32_t r) {
        const auto& d = in.dst;
        pnext_ = 0;
        if (d.file == File::kOutput) {
            if (outv_[d.index * 4 + c] != r) emit(mov(kPh, kPh), vr(outv_[d.index * 4 + c]), kZ, vr(r));
            return;
        }
        if (!in_local(d.index)) {
            const uint32_t t = temp_vreg(d.index, c);
            if (t != r) emit(mov(kPh, kPh), vr(t), kZ, vr(r));
            return;
        }
        if (d.rel != kNoRel) {
            Pred p;
            const Val ad = rel_addr(d.index, d.rel, d.rel_comp, p);
            emit(with_pred(stl(kPh, local_off(d.index, c, true), kPh), p), vr(r), ad, kZ, kZ, 0);
        } else {
            emit(stl(RZ, local_off(d.index, c, false), kPh), vr(r), kZ, kZ, kZ, 0);
        }
    }
    void sat_to(uint32_t d, const Val& t) { emit(f2f(kPh, kPh, Rnd::kN, false, Mod::kSat | kF), vr(d), kZ, t); }
    void set_bool(uint32_t d, Pred p) { emit(selp(kPh, RZ, IImm{0xffffffffu}, Pred{p.n, !p.neg}), vr(d)); }

    // --- operation lowering, each computes one component into register d ---
    void op_mov(uint32_t d, Val a, bool sat) {
        if (sat || a.neg || a.abs) {
            Mod m = mods_a(a) | (sat ? Mod::kSat : Mod::kNone) | kF;
            a.neg = a.abs = false;
            emit(f2f(kPh, srcB(legalB(a, true, false), true), Rnd::kN, false, m), vr(d), kZ, legalB(a, true, false));
        } else {
            mov_to(vr(d), a);
        }
    }
    void op_fadd(uint32_t d, Val a, Val b, bool sat) {
        if (a.k != kVReg && b.k == kVReg) {
            const Val t = a;
            a = b, b = t;
        }
        if (a.k != kVReg && a.k != kZero) a = reg(a, true);
        if (b.k == kImm || b.k == kZero) b = fmods(b);
        b = legalB(b, true, !sat);
        emit(fadd(kPh, R(a), srcB(b, true), mods_a(a) | mods_b(b) | (sat ? Mod::kSat : Mod::kNone) | kF), vr(d), a, b);
    }
    void op_fmul(uint32_t d, Val a, Val b, bool sat, Mod extra = Mod::kNone) {
        if (a.k != kVReg && b.k == kVReg) {
            const Val t = a;
            a = b, b = t;
        }
        if (a.abs || (a.k != kVReg && a.k != kZero)) a = reg(a, true);
        if (b.abs || b.k == kImm || b.k == kZero) b = fmods(b);
        b = legalB(b, true, true);
        const Mod neg = a.neg != b.neg ? Mod::kNegA : Mod::kNone;
        emit(fmul(kPh, R(a), srcB(b, true), neg | (sat ? Mod::kSat : Mod::kNone) | extra | kF), vr(d), a, b);
    }
    void op_ffma(uint32_t d, Val a, Val b, Val c, bool sat) {
        if (a.k != kVReg && b.k == kVReg) {
            const Val t = a;
            a = b, b = t;
        }
        if (a.abs || (a.k != kVReg && a.k != kZero)) a = reg(a, true);
        if (b.abs || b.k == kImm || b.k == kZero) b = fmods(b);
        if (b.k == kImm && (b.v & 0xfff)) b = reg(b, true);
        if (c.abs || c.k == kImm || c.k == kZero) c = fmods(c);
        if (c.k == kImm || (c.k == kCb && b.k != kVReg)) c = reg(c, true);
        const Mod m = (a.neg != b.neg ? Mod::kNegA : Mod::kNone) | (c.neg ? Mod::kNegC : Mod::kNone) |
                      (sat ? Mod::kSat : Mod::kNone) | kF;
        if (c.k == kCb) // b moves to bits 49..54, c takes the c[] field
            emit(ffma(kPh, R(a), kPh, CBuf{c.bank, static_cast<uint16_t>(c.v)}, m), vr(d), a, kZ, b);
        else
            emit(ffma(kPh, R(a), srcB(b, true), R(c), m), vr(d), a, b, c);
    }
    void op_fmnmx(uint32_t d, Val a, Val b, bool max, bool sat) {
        if (a.k != kVReg && b.k == kVReg) {
            const Val t = a;
            a = b, b = t;
        }
        if (a.k != kVReg && a.k != kZero) a = reg(a, true);
        if (b.k == kImm || b.k == kZero) b = fmods(b);
        b = legalB(b, true, false);
        const uint32_t t = sat ? L_.vreg() : d;
        emit(fmnmx(kPh, R(a), srcB(b, true), max, mods_a(a) | mods_b(b) | kF), vr(t), a, b);
        if (sat) sat_to(d, vr(t));
    }
    void op_mufu(uint32_t d, Mufu f, Val a, bool sat) {
        a = reg(a, true);
        const uint32_t t = sat ? L_.vreg() : d;
        emit(mufu(f, kPh, R(a)), vr(t), a);
        if (sat) sat_to(d, vr(t));
    }
    // RRO pre-op then MUFU; RRO takes the modifiers
    void op_rro_mufu(uint32_t d, Mufu f, Val a, bool sat) {
        Mod m = mods_a(a);
        a.neg = a.abs = false;
        if (a.k == kImm) a = fmods(a), m = Mod::kNone;
        a = legalB(a, true, false);
        const uint32_t t = L_.vreg();
        emit(rro(kPh, srcB(a, true), f == Mufu::kEx2, m), vr(t), kZ, a);
        op_mufu(d, f, vr(t), sat);
    }
    void op_fsetp(Pred p, Cmp cc, Val a, Val b) {
        if (a.k != kVReg && b.k == kVReg) {
            const Val t = a;
            a = b, b = t;
            cc = swap_cmp(cc);
        }
        if (a.k != kVReg && a.k != kZero) a = reg(a, true);
        if (b.k == kImm || b.k == kZero) b = fmods(b);
        b = legalB(b, true, false);
        emit(fsetp(p, cc, R(a), srcB(b, true), mods_a(a) | mods_b(b) | kF), kZ, a, b, kZ, 0);
    }
    void op_isetp(Pred p, Cmp cc, Val a, Val b, bool sgn) {
        a.neg = a.abs = b.neg = b.abs = false;
        if (a.k != kVReg && b.k == kVReg) {
            const Val t = a;
            a = b, b = t;
            cc = swap_cmp(cc);
        }
        if (a.k != kVReg && a.k != kZero) a = reg(a, false);
        b = legalB(b, false, false);
        emit(isetp(p, cc, R(a), srcB(b, false), sgn), kZ, a, b, kZ, 0);
    }
    // Integer two-operand op with an optional 32-bit immediate form
    template <class E> void op_int(uint32_t d, Val a, Val b, bool commutative, bool limm, E enc) {
        a.neg = a.abs = b.neg = b.abs = false;
        if (commutative && a.k != kVReg && b.k == kVReg) {
            const Val t = a;
            a = b, b = t;
        }
        if (a.k != kVReg && a.k != kZero) a = reg(a, false);
        b = legalB(b, false, limm);
        emit(enc(R(a), srcB(b, false)), vr(d), a, b);
    }
    void op_idiv(uint32_t d, Val a, Val b, bool sgn, bool mod);
    void op_sign(uint32_t d, Val a, bool sat);
    void op_cmp(const Inst& in, uint32_t d, Val a, Val b);

    void alu(const Inst& in);
    void tex(const Inst& in);
    void tex_manual_txd(const Inst& in, const TexInfo& t, Val layer, const Val* crd, Val dc, const Val* dx, const Val* dy,
                        uint8_t mask, uint32_t* res);
    void entry();
    void cs_entry();
    void gs_entry();
    Val gs_input(const gpu::shader::Src& x, uint8_t c);
    uint8_t out_mask(uint32_t o);
    void gs_out_op(uint8_t stream, bool emit);
    void mem(const Inst& in);
    Val buf_addr(uint8_t b, const Val& off);
    Pred buf_check(uint8_t b, const Val& off, uint32_t add);
    void atom_shared(const Inst& in);
    void image(const Inst& in);
    Val img_unpack(const nv::ImgFmt& f, uint32_t raw, uint8_t m);
    Val img_pack(const nv::ImgFmt& f, const Val* v);
    Val img_addr(uint16_t ib, Val x, Val y, Val z, bool has_y, bool has_z, bool l3d, uint32_t lb, bool linear = false);
    Val pack_unorm(Val x, uint32_t max);
    Val pack_snorm(Val x, uint32_t max, uint32_t bits);
    Val pack_ufloat(Val x, uint32_t mb);
    Val srgb(Val x, bool encode);
    void exit_seq();
    bool prepass();
    bool gs_prepass();
    void flow(const Inst& in, size_t idx);
};

bool Isel::prepass() {
    if (!tv_.resize(m_.temps * 4ull) || !tarr_.resize(m_.temps) || !abase_.resize(m_.arrays.size()) || !acomp_.resize(m_.arrays.size()) || !ashift_.resize(m_.arrays.size()) ||
        !inv_.resize(m_.inputs.size() * 4) || !outv_.resize(m_.outputs.size() * 4) ||
        !in_read_.resize(m_.inputs.size()) || !out_wr_.resize(m_.outputs.size()) || !ssy_.resize(m_.code.size()) ||
        !pcnt_.resize(m_.code.size()) || !fp_rank_.resize(m_.outputs.size()))
        return fail("out of memory");
    for (uint32_t& v : tv_) v = kNoV;
    for (int32_t& a : tarr_) a = -1;
    for (uint32_t& v : inv_) v = kNoV;
    for (uint32_t& v : outv_) v = L_.vreg();
    for (uint32_t& b : abase_) b = kNoV;
    for (uint8_t& c : acomp_) c = 0;

    // Arrays accessed with a relative index live in l[]
    // Elements take the components the program uses: 4, 8 or 16 bytes, as Mesa packs arrays
    auto touch = [&](uint32_t index, uint8_t comps) {
        for (uint32_t a = 0; a < m_.arrays.size(); ++a)
            if (index >= m_.arrays[a].first && index - m_.arrays[a].first < m_.arrays[a].len) acomp_[a] |= comps;
    };
    for (const Inst& in : m_.code) {
        if (in.dst.file == File::kTemp) touch(in.dst.index, in.dst.mask);
        for (int s = 0; s < 3; ++s)
            if (in.src[s].file == File::kTemp) touch(in.src[s].index, phys_read(in, s));
    }
    auto mark = [&](uint32_t index) {
        for (uint32_t a = 0; a < m_.arrays.size(); ++a)
            if (index >= m_.arrays[a].first && index - m_.arrays[a].first < m_.arrays[a].len && abase_[a] == kNoV) {
                ashift_[a] = static_cast<uint8_t>(acomp_[a] < 2 ? 2 : acomp_[a] < 4 ? 3 : 4);
                abase_[a] = L_.local_bytes;
                L_.local_bytes += m_.arrays[a].len << ashift_[a];
            }
    };
    for (const Inst& in : m_.code) {
        if (in.dst.file == File::kTemp && in.dst.rel != kNoRel) mark(in.dst.index);
        for (const auto& s : in.src)
            if (s.file == File::kTemp && s.rel != kNoRel) mark(s.index);
    }
    for (uint32_t a = 0; a < m_.arrays.size(); ++a)
        if (abase_[a] != kNoV)
            for (uint32_t t = m_.arrays[a].first; t < m_.arrays[a].first + m_.arrays[a].len; ++t)
                tarr_[t] = static_cast<int32_t>(a);

    // Usage masks and constant ranges
    for (const Inst& in : m_.code) {
        for (int s = 0; s < 3; ++s) {
            const auto& x = in.src[s];
            if (x.file == File::kInput) in_read_[x.index] |= phys_read(in, s);
            if (x.file == File::kConst && (x.buf >= 15 || x.index >= 0x1000)) return fail("constant buffer binding >= 15 or offset >= 64 KiB");
        }
        if (in.dst.file == File::kOutput) out_wr_[in.dst.index] |= in.dst.mask;
        if (in.op == Op::kKill) p_.kills = true;
        if (in.op == Op::kLdG || in.op == Op::kStG || in.op == Op::kAtomG) {
            if (in.unit >= kSm20MaxBufs) return fail("storage buffer binding >= kSm20MaxBufs");
            p_.sbuf_mask |= 1u << in.unit;
            p_.mem_access = true, p_.stores |= in.op != Op::kLdG;
        }
        if (in.op == Op::kLdImg || in.op == Op::kStImg || in.op == Op::kAtomImg) {
            if (in.unit >= 32 || !o_.images) return fail("image unit without a bound format");
            if (gpu::shader::is_ms(in.target)) return fail("multisampled images are not implemented");
            p_.img_units |= 1u << in.unit;
            p_.mem_access = true, p_.stores |= in.op != Op::kLdImg;
        }
        if (in.op == Op::kBarrier) p_.barriers = true;
        if (op_info(in.op).cls == OpClass::kTex) p_.tex_mask |= 1u << hw_unit(in.unit);
    }

    if (__builtin_popcount(p_.img_units) > static_cast<int>(kSm20MaxImages)) return fail("more than kSm20MaxImages images");
    if (gs_ && !gs_prepass()) return false;

    // Control flow: SSY only where both arms reach the merge point (nv50_ir_from_nir visit(nir_if)), depth <= 6
    struct Open {
        size_t at, els;
        uint32_t depth;
    };
    Vec<Open> st;
    auto terminated = [&](size_t from, size_t to) { // (from, to) exclusive
        for (size_t i = to; i-- > from + 1;) {
            if (m_.code[i].op == Op::kNop) continue;
            const Op o = m_.code[i].op;
            return o == Op::kBreak || o == Op::kCont || o == Op::kRet;
        }
        return false;
    };
    uint32_t if_depth = 0;
    for (size_t i = 0; i < m_.code.size(); ++i) {
        switch (m_.code[i].op) {
        case Op::kIf: st.push({i, 0, ++if_depth}); break;
        case Op::kLoop: st.push({i, 0, 0}); break;
        case Op::kElse: st.back().els = i; break;
        case Op::kEndIf: {
            const Open o = st.back();
            st.pop(), --if_depth;
            const size_t then_end = o.els ? o.els : i;
            ssy_[o.at] = !terminated(o.at, then_end) && !(o.els && terminated(o.els, i)) && o.depth <= 6;
            break;
        }
        case Op::kEndLoop: st.pop(); break;
        case Op::kCont:
            for (size_t k = st.size(); k-- > 0;)
                if (m_.code[st[k].at].op == Op::kLoop) {
                    pcnt_[st[k].at] = 1;
                    break;
                }
            break;
        default: break;
        }
    }
    if (st.failed()) return fail("out of memory");

    // FP outputs: colours packed by render target order, depth after the last colour (nvc0_fp_assign_output_slots)
    if (fp_) {
        // the second source colour of blending is the output of render target 1 (Mesa nvc0: colour index 1)
        uint32_t ncol = 0;
        for (uint8_t rt = 0; rt < 8; ++rt)
            for (uint32_t o = 0; o < m_.outputs.size(); ++o) {
                const Io& io = m_.outputs[o];
                if (!(io.sem == Sem::kColor && io.index == rt) && !(io.sem == Sem::kColor1 && rt == 1)) continue;
                if (sph_.color_rts & (1u << rt)) return fail("second colour beside colour output 1");
                fp_rank_[o] = 4 * ncol++;
                sph_.color_rts |= static_cast<uint8_t>(1u << rt);
                if (io.sem == Sem::kColor1 && out_wr_[o]) p_.dual_source = true;
            }
        for (uint32_t o = 0; o < m_.outputs.size(); ++o) {
            const Io& io = m_.outputs[o];
            if (io.sem == Sem::kColor && io.index >= 8) return fail("colour output index >= 8");
            if (io.sem == Sem::kDepth && !m_.early_depth) fp_rank_[o] = 4 * ncol, sph_.depth = p_.writes_depth = true;
        }
        p_.color_mask = sph_.color_rts;
    }
    return true;
}

void Isel::entry() {
    if (cs_) return cs_entry();
    if (gs_) return gs_entry();
    for (uint32_t i = 0; i < m_.inputs.size(); ++i) {
        const Io& io = m_.inputs[i];
        const uint32_t base = sm20_attr_addr(m_.stage, false, io.sem, io.index);
        if (base == ~0u) {
            fail("unsupported input semantic or index");
            return;
        }
        uint8_t rd = in_read_[i];
        if (io.sem == Sem::kVertexId || io.sem == Sem::kInstanceId || io.sem == Sem::kFrontFace || io.sem == Sem::kFog)
            rd &= 1;
        if (io.sem == Sem::kPointCoord) rd &= 3;
        if (!fp_) {
            if (rd && io.sem == Sem::kGeneric) p_.attr_mask |= 1u << io.index;
            if (rd && io.sem == Sem::kVertexId) p_.vertex_id = true;
            if (rd && io.sem == Sem::kInstanceId) p_.instance_id = true;
            for (uint8_t c = 0; c < 4; ++c)
                if (rd & (1u << c)) {
                    const uint32_t v = inv_[i * 4 + c] = L_.vreg();
                    emit(ald(kPh, static_cast<uint16_t>(base + c * 4), 1), vr(v));
                    sph_.in[(base + c * 4) / 4] = 1;
                }
            continue;
        }
        Ipa mode = Ipa::kPerspective;
        uint8_t hdr = 2;
        if (io.sem == Sem::kFragCoord || io.sem == Sem::kPointCoord || io.interp == Interp::kNoPerspective)
            mode = Ipa::kLinear, hdr = 3;
        if (io.sem == Sem::kFrontFace || io.interp == Interp::kFlat || (o_.flatshade && io.sem == Sem::kColor))
            mode = Ipa::kFlat, hdr = 1;
        if (mode == Ipa::kPerspective && rd && w_ == kNoV) {
            w_ = L_.vreg();
            emit(ipa(kPh, 0x7c, Ipa::kLinear), vr(w_));
            emit(mufu(Mufu::kRcp, kPh, kPh), vr(w_), vr(w_));
        }
        for (uint8_t c = 0; c < 4; ++c) {
            if (!(rd & (1u << c))) continue;
            const uint16_t a = static_cast<uint16_t>(base + c * 4);
            const uint32_t v = inv_[i * 4 + c] = L_.vreg();
            emit(ipa(kPh, a, mode, mode == Ipa::kPerspective ? kPh : RZ, io.centroid), vr(v), kZ,
                 mode == Ipa::kPerspective ? vr(w_) : kZ);
            sph_.in[a / 4] = hdr;
            // y origin flip from the driver constants c0[0x10] / c0[0x18]
            if (c == 1 && (io.sem == Sem::kFragCoord || io.sem == Sem::kPointCoord)) {
                const uint16_t off = io.sem == Sem::kFragCoord ? 0x10 : 0x18;
                const uint32_t k = L_.vreg(), y = L_.vreg();
                emit(mov(kPh, CBuf{0, static_cast<uint16_t>(off + 4)}), vr(k));
                emit(ffma(kPh, kPh, CBuf{0, off}, kPh, kF), vr(y), vr(v), kZ, vr(k));
                inv_[i * 4 + c] = y;
                p_.cbuf_mask |= 1;
            }
        }
    }
    if (fp_) sph_.in[0x7c / 4] = 3; // FRAG_COORD_UMASK.w is required (nvc0_fp_gen_header)
}

// Components of output o the program writes; records point size and clip distances
uint8_t Isel::out_mask(uint32_t o) {
    const Io& io = m_.outputs[o];
    uint8_t wr = out_wr_[o];
    if (io.sem == Sem::kPointSize || io.sem == Sem::kFog || io.sem == Sem::kPrimitiveId || io.sem == Sem::kLayer ||
        io.sem == Sem::kViewport)
        wr &= 1;
    if (wr && io.sem == Sem::kPointSize) p_.point_size = true;
    if (wr && io.sem == Sem::kClipDist) p_.clip_mask |= static_cast<uint8_t>((wr & 0xf) << (4 * io.index));
    return wr;
}

void Isel::exit_seq() {
    if (gs_) { // the final output handle in R0 (Mesa nvc0 lowering of geometry programs)
        const uint32_t off = static_cast<uint32_t>(L_.imp.size()), f = L_.fixed(0);
        emit(mov(kPh, kPh), vr(f), kZ, vr(gs_h_));
        L_.imp.push(f);
        LInst& x = L_.put(exit(), Kind::kExit);
        x.imp_off = off, x.imp_n = 1;
        return;
    }
    if (!fp_) {
        for (uint32_t o = 0; o < m_.outputs.size(); ++o) {
            const Io& io = m_.outputs[o];
            const uint32_t base = sm20_attr_addr(m_.stage, true, io.sem, io.index);
            if (base == ~0u) {
                fail("unsupported output semantic or index");
                return;
            }
            const uint8_t wr = out_mask(o);
            for (uint8_t c = 0; c < 4; ++c)
                if (wr & (1u << c)) {
                    const uint16_t a = static_cast<uint16_t>(base + c * 4);
                    emit(ast(a, kPh, 1), kZ, kZ, vr(outv_[o * 4 + c]), kZ, 0);
                    sph_.out[a / 4] = 1;
                }
        }
        L_.put(exit(), Kind::kExit);
        return;
    }
    // FP: outputs into the registers the SPH output map assigns, kept alive by the EXIT
    const uint32_t off = static_cast<uint32_t>(L_.imp.size());
    for (uint32_t o = 0; o < m_.outputs.size(); ++o) {
        const Io& io = m_.outputs[o];
        if (io.sem == Sem::kDepth && m_.early_depth) continue; // tested before the shader: no effect
        const uint8_t wr = io.sem == Sem::kDepth ? static_cast<uint8_t>(out_wr_[o] & 1) : out_wr_[o];
        for (uint8_t c = 0; c < 4; ++c) {
            if (!(wr & (1u << c))) continue;
            const uint32_t phys = fp_rank_[o] + (io.sem == Sem::kDepth ? 0 : c);
            if (phys > 62) {
                fail("fragment outputs exceed the register file");
                return;
            }
            const uint32_t f = L_.fixed(static_cast<uint8_t>(phys));
            emit(mov(kPh, kPh), vr(f), kZ, vr(outv_[o * 4 + c]));
            L_.imp.push(f);
        }
    }
    LInst& x = L_.put(exit(), Kind::kExit);
    x.imp_off = off, x.imp_n = static_cast<uint32_t>(L_.imp.size()) - off;
}

// ---- geometry programs: inputs by vertex address (PFETCH), outputs to the handle OUT returns ----

bool Isel::gs_prepass() {
    using gpu::shader::GsPrim;
    const uint32_t nv = gpu::shader::gs_prim_vertices(m_.gs_in);
    for (const Io& io : m_.inputs)
        if (io.sem != Sem::kInvocationId && sm20_attr_addr(m_.stage, false, io.sem, io.index) == ~0u)
            return fail("unsupported input semantic or index");
    uint32_t words = 0;
    for (uint32_t o = 0; o < m_.outputs.size(); ++o) {
        const Io& io = m_.outputs[o];
        if (sm20_attr_addr(m_.stage, true, io.sem, io.index) == ~0u) return fail("unsupported output semantic or index");
        words += static_cast<uint32_t>(__builtin_popcount(out_mask(o)));
    }
    // GL max_geometry_total_output_components as Mesa nvc0 reports it
    if (words * (m_.gs_max_vertices ? m_.gs_max_vertices : 1u) > 1024) return fail("geometry output components exceed 1024");
    uint32_t emits = 0, depth = 0;
    bool emit_loop = false;
    for (const Inst& in : m_.code) {
        depth += in.op == Op::kLoop, depth -= in.op == Op::kEndLoop;
        if (in.op == Op::kEmit) ++emits, emit_loop |= depth != 0;
        for (const auto& x : in.src)
            if (x.file == File::kInput && !gpu::shader::prim_input(m_.inputs[x.index].sem) && x.rel == kNoRel) {
                if (x.buf >= nv) return fail("geometry input vertex out of range");
                gs_vtx_used_ |= static_cast<uint8_t>(1u << x.buf);
            }
    }
    // more vertices than max_vertices are dropped; counted where the program may emit them
    gs_counted_ = emit_loop || emits > m_.gs_max_vertices;
    sph_.gs_prim = m_.gs_out == GsPrim::kPoints ? 1 : m_.gs_out == GsPrim::kLines ? 6 : 7;
    sph_.gs_invocations = m_.gs_invocations;
    sph_.gs_vertices = m_.gs_max_vertices ? m_.gs_max_vertices : 1;
    return true;
}

void Isel::gs_entry() {
    gs_h_ = L_.vreg();
    emit(mov(kPh, RZ), vr(gs_h_));
    if (gs_counted_) {
        gs_cnt_ = L_.vreg();
        emit(mov(kPh, RZ), vr(gs_cnt_));
    }
    for (uint32_t v = 0; v < 6; ++v)
        if (gs_vtx_used_ >> v & 1) {
            gs_vtx_[v] = L_.vreg();
            emit(pfetch(kPh, RZ, static_cast<uint16_t>(v)), vr(gs_vtx_[v]));
        }
    for (uint32_t i = 0; i < m_.inputs.size(); ++i) {
        const Io& io = m_.inputs[i];
        if (!(in_read_[i] & 1) || !gpu::shader::prim_input(io.sem)) continue;
        const uint32_t v = inv_[i * 4] = L_.vreg();
        if (io.sem == Sem::kInvocationId) {
            emit(s2r(kPh, SReg::kInvocationId), vr(v));
        } else {
            const uint32_t a = sm20_attr_addr(m_.stage, false, io.sem, io.index);
            emit(ald(kPh, static_cast<uint16_t>(a), 1), vr(v));
            sph_.in[a / 4] = 1;
        }
    }
}

// Component c of an input of vertex x.buf (+ r[x.rel]); 0 for vertices outside the primitive
Val Isel::gs_input(const gpu::shader::Src& x, uint8_t c) {
    const Io& io = m_.inputs[x.index];
    const uint32_t a = sm20_attr_addr(m_.stage, false, io.sem, io.index) + c * 4u;
    sph_.in[a / 4] = 1;
    const uint32_t d = L_.vreg();
    if (x.rel == kNoRel) {
        emit(ald(kPh, static_cast<uint16_t>(a), 1, kPh), vr(d), kZ, vr(gs_vtx_[x.buf]));
        return vr(d);
    }
    const uint8_t p0 = pnext_;
    Val idx = read_temp(x.rel, x.rel_comp);
    if (x.buf) {
        const Val t = vr(L_.vreg());
        emit(iadd(kPh, kPh, IImm{x.buf}), t, idx);
        idx = t;
    }
    const Pred p = pnew();
    emit(isetp(p, Cmp::kLt, kPh, IImm{gpu::shader::gs_prim_vertices(m_.gs_in)}, false), kZ, idx);
    const Val vt = vr(L_.vreg());
    emit(mov(kPh, RZ), vr(d));
    emitp(pfetch(kPh, kPh, 0), p, vt, idx);
    emitp(ald(kPh, static_cast<uint16_t>(a), 1, kPh), p, vr(d), kZ, vt);
    pnext_ = p0;
    return vr(d);
}

// EmitVertex: the written outputs to the vertex of the handle, then OUT.EMIT; EndPrimitive: OUT.RESTART
void Isel::gs_out_op(uint8_t stream, bool emit_v) {
    if (stream > 3) {
        fail("vertex stream above 3");
        return;
    }
    Pred p = PT;
    if (emit_v && gs_counted_) {
        p = pnew();
        emit(isetp(p, Cmp::kLt, kPh, IImm{m_.gs_max_vertices}, false), kZ, vr(gs_cnt_));
    }
    if (emit_v)
        for (uint32_t o = 0; o < m_.outputs.size(); ++o) {
            const Io& io = m_.outputs[o];
            const uint32_t base = sm20_attr_addr(m_.stage, true, io.sem, io.index);
            const uint8_t wr = out_mask(o);
            for (uint8_t c = 0; c < 4; ++c)
                if (wr >> c & 1) {
                    const uint16_t a = static_cast<uint16_t>(base + c * 4);
                    emit(with_pred(ast(a, kPh, 1, kPh), p), kZ, kZ, vr(outv_[o * 4 + c]), vr(gs_h_), 0);
                    sph_.out[a / 4] = 1;
                }
        }
    emitp(gs_out(kPh, kPh, emit_v, !emit_v, stream), p, vr(gs_h_), vr(gs_h_));
    if (emit_v && gs_counted_) emit(iadd(kPh, kPh, IImm{1}), vr(gs_cnt_), vr(gs_cnt_));
}

// Unsigned division by reciprocal estimate with two corrections (nir_lower_idiv / AMDGPU expandDivRem32)
void Isel::op_idiv(uint32_t d, Val a, Val b, bool sgn, bool mod) {
    a = reg(a, false), b = reg(b, false);
    Val n = a, dv = b;
    if (sgn) {
        n = vr(L_.vreg()), dv = vr(L_.vreg());
        emit(i2i(kPh, kPh, true, true, false), n, kZ, a);
        emit(i2i(kPh, kPh, true, true, false), dv, kZ, b);
    }
    const Val f = vr(L_.vreg()), rcp = vr(L_.vreg()), nd = vr(L_.vreg()), t = vr(L_.vreg());
    const Val q = vr(L_.vreg()), r = vr(L_.vreg());
    emit(i2f(kPh, kPh, false), f, kZ, dv);
    emit(mufu(Mufu::kRcp, kPh, kPh), f, f);
    emit(fmul(kPh, kPh, FImm{0x4f7ffffeu}, kF), f, f); // 2^32 - 512
    emit(f2i(kPh, kPh, false, Rnd::kZ, kF), rcp, kZ, f);
    emit(iadd(kPh, RZ, kPh, false, true), nd, kZ, dv);
    emit(imul(kPh, kPh, kPh), t, rcp, nd);
    emit(imul(kPh, kPh, kPh, true), t, rcp, t);
    emit(iadd(kPh, kPh, kPh), rcp, rcp, t);
    emit(imul(kPh, kPh, kPh, true), q, n, rcp);
    emit(imul(kPh, kPh, kPh), t, q, dv);
    emit(iadd(kPh, kPh, kPh, false, true), r, n, t);
    for (int k = 0; k < 2; ++k) {
        const Pred p = pnew();
        emit(isetp(p, Cmp::kGe, kPh, kPh, false), kZ, r, dv, kZ, 0);
        if (!mod) emitp(iadd(kPh, kPh, IImm{1}), p, q, q);
        emitp(iadd(kPh, kPh, kPh, false, true), p, r, r, dv);
    }
    mov_to(vr(d), mod ? r : q);
    if (sgn) {
        Val sv = a;
        if (!mod) {
            sv = vr(L_.vreg());
            emit(lop(kPh, LogicOp::kXor, kPh, kPh), sv, a, b);
        }
        const Pred p = pnew();
        emit(isetp(p, Cmp::kLt, kPh, RZ, true), kZ, sv, kZ, kZ, 0);
        emitp(iadd(kPh, RZ, kPh, false, true), p, vr(d), kZ, vr(d));
    }
    const Pred z = pnew(); // x / 0 = 0 and x % 0 = 0
    emit(isetp(z, Cmp::kEq, kPh, RZ, false), kZ, dv, kZ, kZ, 0);
    emitp(mov(kPh, RZ), z, vr(d));
}

void Isel::op_sign(uint32_t d, Val a, bool sat) {
    const Pred gt = pnew(), lt = pnew();
    op_fsetp(gt, Cmp::kGt, a, kZ);
    op_fsetp(lt, Cmp::kLt, a, kZ);
    const uint32_t t = sat ? L_.vreg() : d;
    emit(mov(kPh, RZ), vr(t));
    emitp(mov(kPh, FImm{f2u(1.0f)}), gt, vr(t));
    emitp(mov(kPh, FImm{f2u(-1.0f)}), lt, vr(t));
    if (sat) sat_to(d, vr(t));
}

void Isel::op_cmp(const Inst& in, uint32_t d, Val a, Val b) {
    const Pred p = pnew();
    switch (in.op) {
    case Op::kSlt: op_fsetp(p, Cmp::kLt, a, b); break;
    case Op::kSle: op_fsetp(p, Cmp::kLe, a, b); break;
    case Op::kSeq: op_fsetp(p, Cmp::kEq, a, b); break;
    case Op::kSne: op_fsetp(p, Cmp::kNeu, a, b); break; // unordered: NaN != x
    case Op::kSge: op_fsetp(p, Cmp::kGe, a, b); break;
    case Op::kSgt: op_fsetp(p, Cmp::kGt, a, b); break;
    case Op::kILt: op_isetp(p, Cmp::kLt, a, b, true); break;
    case Op::kIGe: op_isetp(p, Cmp::kGe, a, b, true); break;
    case Op::kIEq: op_isetp(p, Cmp::kEq, a, b, false); break;
    case Op::kINe: op_isetp(p, Cmp::kNe, a, b, false); break;
    case Op::kULt: op_isetp(p, Cmp::kLt, a, b, false); break;
    case Op::kUGe: op_isetp(p, Cmp::kGe, a, b, false); break;
    default: break;
    }
    set_bool(d, p);
}

void Isel::alu(const Inst& in) {
    const bool alias = aliases(in);
    // neg / abs and saturation apply to float class ops only (Mov / Sel included, compares excluded)
    const OpClass cls = op_info(in.op).cls;
    const bool int_op = cls == OpClass::kI;
    const bool sat = in.dst.sat && !int_op && !(in.op >= Op::kSlt && in.op <= Op::kSgt);
    uint32_t res[4] = {kNoV, kNoV, kNoV, kNoV};
    const uint8_t mask = in.dst.mask;

    if (in.op == Op::kDp2 || in.op == Op::kDp3 || in.op == Op::kDp4) {
        const uint8_t n = in.op == Op::kDp2 ? 2 : in.op == Op::kDp3 ? 3 : 4;
        uint8_t first = 0;
        while (!(mask & (1u << first))) ++first;
        const uint32_t t = popcount4(mask) == 1 ? res_vreg(in, first, alias) : L_.vreg();
        op_fmul(t, src(in, 0, 0), src(in, 1, 0), sat && n == 1);
        for (uint8_t k = 1; k < n; ++k) op_ffma(t, src(in, 0, k), src(in, 1, k), vr(t), sat && k == n - 1);
        for (uint8_t c = 0; c < 4; ++c)
            if (mask & (1u << c)) res[c] = t;
        for (uint8_t c = 0; c < 4; ++c)
            if (res[c] != kNoV) commit(in, c, res[c]);
        return;
    }

    for (uint8_t c = 0; c < 4; ++c) {
        if (!(mask & (1u << c))) continue;
        pnext_ = 0;
        const uint32_t d = res[c] = res_vreg(in, c, alias);
        const uint8_t ns = op_info(in.op).srcs;
        Val s0 = ns > 0 ? src(in, 0, c) : kZ;
        Val s1 = ns > 1 ? src(in, 1, c) : kZ;
        Val s2 = ns > 2 ? src(in, 2, c) : kZ;
        if (int_op) s0.neg = s0.abs = s1.neg = s1.abs = s2.neg = s2.abs = false;
        switch (in.op) {
        case Op::kMov: op_mov(d, s0, sat); break;
        case Op::kSel: {
            s0.neg = s0.abs = false;
            if (s0.k == kImm || s0.k == kZero) {
                op_mov(d, s0.k == kImm ? s1 : s2, sat);
                break;
            }
            const Pred p = pnew();
            op_isetp(p, Cmp::kNe, s0, kZ, false);
            Pred sel = p;
            s1 = fmods(s1), s2 = fmods(s2);
            if (s1.k != kVReg && s2.k == kVReg) {
                const Val t = s1;
                s1 = s2, s2 = t, sel.neg = !sel.neg;
            }
            if (s1.k != kVReg && s1.k != kZero) s1 = reg(s1, false);
            s2 = legalB(s2, false, false);
            const uint32_t t = sat ? L_.vreg() : d;
            emit(selp(kPh, R(s1), srcB(s2, false), sel), vr(t), s1, s2);
            if (sat) sat_to(d, vr(t));
            break;
        }
        case Op::kAdd: op_fadd(d, s0, s1, sat); break;
        case Op::kMul: op_fmul(d, s0, s1, sat); break;
        case Op::kMad: op_ffma(d, s0, s1, s2, sat); break;
        case Op::kDiv: { // a * rcp(b) (NVC0LoweringPass::handleDIV)
            const uint32_t r = L_.vreg();
            op_mufu(r, Mufu::kRcp, s1, false);
            op_fmul(d, vr(r), s0, sat);
            break;
        }
        case Op::kMin: op_fmnmx(d, s0, s1, false, sat); break;
        case Op::kMax: op_fmnmx(d, s0, s1, true, sat); break;
        case Op::kRcp: op_mufu(d, Mufu::kRcp, s0, sat); break;
        case Op::kRsq: op_mufu(d, Mufu::kRsq, s0, sat); break;
        case Op::kSqrt: { // rcp(rsq(x)): exact for 0, -0, inf (handleSQRT)
            const uint32_t r = L_.vreg();
            op_mufu(r, Mufu::kRsq, s0, false);
            op_mufu(d, Mufu::kRcp, vr(r), sat);
            break;
        }
        case Op::kExp2: op_rro_mufu(d, Mufu::kEx2, s0, sat); break;
        case Op::kLog2: op_mufu(d, Mufu::kLg2, s0, sat); break;
        case Op::kPow: { // ex2(lg2(x) * y) with 0 * inf = 0, so pow(x, 0) = 1 (NV50LoweringPreSSA::handlePOW)
            const uint32_t l = L_.vreg(), mm = L_.vreg();
            op_mufu(l, Mufu::kLg2, s0, false);
            op_fmul(mm, vr(l), s1, false, Mod::kDnz);
            op_rro_mufu(d, Mufu::kEx2, vr(mm), sat);
            break;
        }
        case Op::kSin: op_rro_mufu(d, Mufu::kSin, s0, sat); break;
        case Op::kCos: op_rro_mufu(d, Mufu::kCos, s0, sat); break;
        case Op::kFloor:
        case Op::kCeil:
        case Op::kTrunc:
        case Op::kRound: {
            const Rnd r = in.op == Op::kFloor ? Rnd::kM : in.op == Op::kCeil ? Rnd::kP : in.op == Op::kTrunc ? Rnd::kZ : Rnd::kN;
            const Mod m = mods_a(s0) | (sat ? Mod::kSat : Mod::kNone) | kF;
            s0.neg = s0.abs = false;
            s0 = legalB(s0, true, false);
            emit(f2f(kPh, srcB(s0, true), r, true, m), vr(d), kZ, s0);
            break;
        }
        case Op::kFract: { // x - floor(x)
            const uint32_t fl = L_.vreg();
            const Val x = s0;
            Val xb = s0;
            xb.neg = xb.abs = false;
            xb = legalB(xb, true, false);
            emit(f2f(kPh, srcB(xb, true), Rnd::kM, true, mods_a(x) | kF), vr(fl), kZ, xb);
            Val nf = vr(fl);
            nf.neg = true;
            op_fadd(d, x, nf, sat);
            break;
        }
        case Op::kSign: op_sign(d, s0, sat); break;
        case Op::kDdx:
        case Op::kDdy: {
            const Val a = reg(s0, true);
            const uint32_t t = sat ? L_.vreg() : d;
            const bool x = in.op == Op::kDdx;
            emit(quadop(kPh, R(a), R(a), x ? kQopDdx : kQopDdy, x ? kLaneSwapH : kLaneSwapV), vr(t), a, a);
            if (sat) sat_to(d, vr(t));
            break;
        }
        case Op::kSlt:
        case Op::kSle:
        case Op::kSeq:
        case Op::kSne:
        case Op::kSge:
        case Op::kSgt:
        case Op::kILt:
        case Op::kIGe:
        case Op::kIEq:
        case Op::kINe:
        case Op::kULt:
        case Op::kUGe: op_cmp(in, d, s0, s1); break;
        case Op::kIAdd: op_int(d, s0, s1, true, true, [](Reg a, Src b) { return iadd(kPh, a, b); }); break;
        case Op::kISub:
            s1.neg = s1.abs = false;
            if (s1.k == kImm) {
                op_int(d, s0, imm(0u - s1.v), true, true, [](Reg a, Src b) { return iadd(kPh, a, b); });
            } else {
                op_int(d, s0, s1, false, false, [](Reg a, Src b) { return iadd(kPh, a, b, false, true); });
            }
            break;
        case Op::kIMul: op_int(d, s0, s1, true, true, [](Reg a, Src b) { return imul(kPh, a, b); }); break;
        case Op::kINeg: op_int(d, kZ, s0, false, false, [](Reg a, Src b) { return iadd(kPh, a, b, false, true); }); break;
        case Op::kIAbs:
            s0.neg = s0.abs = false;
            s0 = legalB(s0, false, false);
            emit(i2i(kPh, srcB(s0, false), true, true, false), vr(d), kZ, s0);
            break;
        case Op::kIMin: op_int(d, s0, s1, true, false, [](Reg a, Src b) { return imnmx(kPh, a, b, false, true); }); break;
        case Op::kIMax: op_int(d, s0, s1, true, false, [](Reg a, Src b) { return imnmx(kPh, a, b, true, true); }); break;
        case Op::kUMin: op_int(d, s0, s1, true, false, [](Reg a, Src b) { return imnmx(kPh, a, b, false, false); }); break;
        case Op::kUMax: op_int(d, s0, s1, true, false, [](Reg a, Src b) { return imnmx(kPh, a, b, true, false); }); break;
        case Op::kIDiv: op_idiv(d, s0, s1, true, false); break;
        case Op::kUDiv: op_idiv(d, s0, s1, false, false); break;
        case Op::kIMod: op_idiv(d, s0, s1, true, true); break;
        case Op::kUMod: op_idiv(d, s0, s1, false, true); break;
        case Op::kShl:
        case Op::kIShr:
        case Op::kUShr: {
            if (s1.k == kImm) s1 = imm(s1.v & 31);
            const Op o = in.op;
            op_int(d, s0, s1, false, false, [o](Reg a, Src b) {
                return o == Op::kShl ? shl(kPh, a, b) : shr(kPh, a, b, o == Op::kIShr);
            });
            break;
        }
        case Op::kAnd: op_int(d, s0, s1, true, true, [](Reg a, Src b) { return lop(kPh, LogicOp::kAnd, a, b); }); break;
        case Op::kOr: op_int(d, s0, s1, true, true, [](Reg a, Src b) { return lop(kPh, LogicOp::kOr, a, b); }); break;
        case Op::kXor: op_int(d, s0, s1, true, true, [](Reg a, Src b) { return lop(kPh, LogicOp::kXor, a, b); }); break;
        case Op::kNot:
            op_int(d, kZ, s0, false, false, [](Reg a, Src b) { return lop(kPh, LogicOp::kPassB, a, b, false, true); });
            break;
        case Op::kI2F:
        case Op::kU2F: {
            s0.neg = s0.abs = false;
            s0 = legalB(s0, false, false);
            const uint32_t t = sat ? L_.vreg() : d;
            emit(i2f(kPh, srcB(s0, false), in.op == Op::kI2F), vr(t), kZ, s0);
            if (sat) sat_to(d, vr(t));
            break;
        }
        case Op::kF2I:
        case Op::kF2U: { // truncating; F2I saturates and maps NaN to 0
            if (s0.k == kImm) s0 = legalB(s0, true, false);
            emit(f2i(kPh, srcB(s0, true), in.op == Op::kF2I, Rnd::kZ, kF), vr(d), kZ, s0);
            break;
        }
        default: fail("internal: unhandled ALU op"); break;
        }
    }
    for (uint8_t c = 0; c < 4; ++c)
        if (res[c] != kNoV) commit(in, c, res[c]);
}

// Texture sampling: s0 = [layer] + coordinates, s1 = [lod / bias] + [depth reference] (NVC0LoweringPass::handleTEX)
void Isel::tex(const Inst& in) {
    pnext_ = 0;
    const TexInfo t = tex_info(in.target);
    const uint8_t unit = hw_unit(in.unit);
    const bool sat = in.dst.sat && in.op != Op::kTxs; // as the IR interpreter: float_result()
    const uint8_t mask = in.dst.mask;
    const bool alias = aliases(in);
    uint32_t res[4] = {kNoV, kNoV, kNoV, kNoV};

    // Results packed in mask order; shadow compare gives (r, 0, 0, 1) like the software sampler
    auto finish_with = [&](auto comp, uint8_t hwmask, bool shadow) {
        for (uint8_t c = 0; c < 4; ++c) {
            if (!(mask & (1u << c))) continue;
            uint8_t k = 0;
            for (uint8_t j = 0; j < c; ++j) k += (hwmask >> j) & 1;
            const Val v = !shadow ? comp(k) : c == 0 ? comp(0) : imm(c == 3 ? f2u(1.0f) : 0);
            const uint32_t d = res[c] = res_vreg(in, c, alias);
            if (sat && v.k == kVReg) sat_to(d, v);
            else mov_to(vr(d), v);
        }
        for (uint8_t c = 0; c < 4; ++c)
            if (res[c] != kNoV) commit(in, c, res[c]);
    };
    auto finish = [&](uint32_t r, uint8_t hwmask, bool shadow) {
        finish_with([&](uint8_t k) { return vr(r, k); }, hwmask, shadow);
    };
    auto tuple = [&](const Val* v, unsigned n) -> Val {
        if (!n) return kZ;
        if (n == 1) return reg(v[0], true);
        const uint32_t tv = L_.vreg(static_cast<uint8_t>(n));
        for (unsigned k = 0; k < n; ++k) mov_to(vr(tv, static_cast<uint8_t>(k)), fmods(v[k]));
        return vr(tv);
    };
    const bool offs = has_tex_offset(in);
    const Val offw = imm(tex_offset_word(in.offset));
    auto texinst = [&](Insn bits, const Val& d, const Val& a, const Val& b) {
        LInst& i = emit(offs ? tex_offsets(bits) : bits, d, a, b);
        i.early_clobber = true;
    };

    if (in.op == Op::kTxs) {
        const Val lod = is_ms(in.target) ? kZ : reg(src(in, 0, 0), false); // the TIC holds pixel sizes
        const uint32_t r = L_.vreg(popcount4(mask));
        texinst(txq(kPh, R(lod), unit, unit, mask), vr(r), lod, kZ);
        finish(r, mask, false);
        return;
    }

    // Coordinates, layer and reference as IR components
    const bool lodq = in.op == Op::kLodq, gather = in.op == Op::kTg4;
    Val crd[3] = {}, layer = kZ, dc = kZ;
    for (uint8_t k = 0; k < t.nc; ++k) crd[k] = src(in, 0, k);
    if (t.array) layer = src(in, 0, t.nc);
    if (t.shadow && in.op != Op::kTxf && !lodq)
        dc = in.target == TexTarget::kShadowCubeArray ? src(in, 1, 1) : src(in, 0, static_cast<uint8_t>(t.nc + t.array));

    if (in.op == Op::kTxf) { // integer texel coordinates; cube faces addressed as 2D array layers
        Val lay = layer;
        TexHwDim dim = t.dim;
        uint8_t nc = t.nc;
        if (t.cube) {
            const Val face = reg(crd[2], false);
            nc = 2, dim = TexHwDim::k2dArray;
            if (t.array) {
                const Val l6 = vr(L_.vreg());
                emit(imul(kPh, kPh, IImm{6}), l6, reg(layer, false));
                lay = vr(L_.vreg());
                emit(iadd(kPh, kPh, kPh), lay, l6, face);
            } else {
                lay = face;
            }
        }
        Val s0v[4];
        unsigned n0 = 0;
        if (t.array || t.cube) { // clamp negative layers to 0xffff: out of range (handleTEX)
            const Val l = vr(L_.vreg());
            emit(imnmx(kPh, kPh, IImm{0xffff}, false, false), l, reg(lay, false));
            s0v[n0++] = l;
        }
        for (uint8_t k = 0; k < nc; ++k) {
            Val c = crd[k];
            c.neg = c.abs = false;
            s0v[n0++] = c;
        }
        Val lod = src(in, 1, 0); // multisampled: the sample index, as the hardware takes it
        lod.neg = lod.abs = false;
        const bool ms = is_ms(in.target);
        const bool lz = ms || lod.k == kZero || in.target == TexTarget::kBuffer; // buffers have no levels
        Val s1v[3];
        unsigned n1 = 0;
        if (!lz) s1v[n1++] = lod;
        if (offs) s1v[n1++] = offw;
        if (ms) s1v[n1++] = lod;
        const Val a = tuple(s0v, n0), b = tuple(s1v, n1);
        const uint32_t r = L_.vreg(popcount4(mask));
        const Insn ti = texop(TexOp::kTld, kPh, R(a), R(b), unit, unit, mask, dim, false, lz ? TexLod::kZero : TexLod::kLod);
        texinst(ms ? tex_ms(ti) : ti, vr(r), a, b);
        finish(r, mask, false);
        return;
    }

    // Projection divides the coordinates and the reference by s0.w
    if (in.op == Op::kTxp) {
        const uint32_t rq = L_.vreg();
        op_mufu(rq, Mufu::kRcp, src(in, 0, 3), false);
        for (uint8_t k = 0; k < t.nc; ++k) {
            const uint32_t v = L_.vreg();
            op_fmul(v, crd[k], vr(rq), false);
            crd[k] = vr(v);
        }
        if (t.shadow && t.nc + t.array != 3) { // a reference in .w is not projected
            const uint32_t v = L_.vreg();
            op_fmul(v, dc, vr(rq), false);
            dc = vr(v);
        }
    }
    // Array layer as u16: saturating round to nearest
    if (t.array) {
        const Val l = vr(L_.vreg());
        Val lv = fmods(layer);
        lv = legalB(lv, true, false);
        emit(f2i(kPh, srcB(lv, true), false, Rnd::kN, Mod::kSat | kF, 2), l, kZ, lv);
        layer = l;
    }

    const bool txd = in.op == Op::kTxd;
    Val dx[3] = {}, dy[3] = {};
    if (txd)
        for (uint8_t k = 0; k < t.nc; ++k) dx[k] = src(in, 1, k), dy[k] = src(in, 2, k);
    // TXD takes the offsets after the coordinates in s0, four registers at most (NVC0LoweringPass::handleTXD)
    const bool txd_args = t.nc + t.array + (offs ? 1 : 0) > 4;
    const bool manual_txd = txd && (t.cube || t.shadow || t.dim == TexHwDim::k3d || txd_args);
    if (manual_txd && fp_) {
        uint32_t r[4] = {};
        const uint8_t hw = t.shadow ? 1 : mask;
        tex_manual_txd(in, t, layer, crd, dc, dx, dy, hw, r);
        finish_with([&](uint8_t k) { return vr(r[k]); }, hw, t.shadow);
        return;
    }
    // Vertex stage, no quads: an explicit lod from the gradients in texels of level 0 (GL 4.6 equations 8.4 to 8.6
    // with the scale factor from the longer gradient); cube maps scale by the face coordinate derivative
    Val vs_lod = kZ;
    if (manual_txd) {
        Val sz[3];
        if (in.target == TexTarget::kRect || in.target == TexTarget::kShadowRect) {
            for (uint8_t k = 0; k < t.nc; ++k) sz[k] = imm(f2u(1.0f));
        } else {
            const uint8_t dims = t.cube ? 2 : t.nc;
            const uint32_t r = L_.vreg(dims);
            LInst& q = emit(txq(kPh, RZ, unit, unit, static_cast<uint8_t>((1u << dims) - 1)), vr(r), kZ, kZ);
            q.early_clobber = true;
            for (uint8_t k = 0; k < t.nc; ++k) {
                const uint32_t f = L_.vreg();
                emit(i2f(kPh, kPh, true), vr(f), kZ, vr(r, k < dims ? k : 0));
                sz[k] = vr(f);
            }
        }
        if (t.cube) { // 0.5 * size / |major axis|
            Val ab[3];
            for (uint8_t k = 0; k < 3; ++k) ab[k] = reg(crd[k], true), ab[k].abs = true;
            const uint32_t mx = L_.vreg(), hs = L_.vreg(), v = L_.vreg();
            op_fmnmx(mx, ab[0], ab[1], true, false);
            op_fmnmx(mx, ab[2], vr(mx), true, false);
            op_mufu(mx, Mufu::kRcp, vr(mx), false);
            op_fmul(hs, vr(mx), imm(f2u(0.5f)), false);
            op_fmul(v, sz[0], vr(hs), false);
            for (uint8_t k = 0; k < 3; ++k) sz[k] = vr(v);
        }
        uint32_t rho[2];
        for (uint8_t g = 0; g < 2; ++g) {
            rho[g] = L_.vreg();
            for (uint8_t k = 0; k < t.nc; ++k) {
                const uint32_t d = L_.vreg();
                op_fmul(d, g ? dy[k] : dx[k], sz[k], false);
                if (k) op_ffma(rho[g], vr(d), vr(d), vr(rho[g]), false);
                else op_fmul(rho[g], vr(d), vr(d), false);
            }
        }
        const uint32_t r2 = L_.vreg(), lod = L_.vreg();
        op_fmnmx(r2, vr(rho[0]), vr(rho[1]), true, false);
        op_fmnmx(r2, vr(r2), imm(f2u(0x1p-60f)), true, false);
        op_mufu(r2, Mufu::kLg2, vr(r2), false);
        op_fmul(lod, vr(r2), imm(f2u(0.5f)), false);
        vs_lod = vr(lod);
    }

    // Cube coordinates normalised by the major axis (handleTEX)
    if (t.cube) {
        Val ab[3];
        for (uint8_t k = 0; k < 3; ++k) {
            crd[k] = reg(crd[k], true);
            ab[k] = crd[k], ab[k].abs = true;
        }
        const uint32_t mx = L_.vreg();
        op_fmnmx(mx, ab[0], ab[1], true, false);
        op_fmnmx(mx, ab[2], vr(mx), true, false);
        op_mufu(mx, Mufu::kRcp, vr(mx), false);
        for (uint8_t k = 0; k < 3; ++k) {
            const uint32_t v = L_.vreg();
            op_fmul(v, crd[k], vr(mx), false);
            crd[k] = vr(v);
        }
    }

    Val s0v[4], s1v[4];
    unsigned n0 = 0, n1 = 0;
    if (t.array) s0v[n0++] = layer;
    for (uint8_t k = 0; k < t.nc; ++k) s0v[n0++] = crd[k];

    TexLod lod = fp_ ? TexLod::kAuto : TexLod::kZero;
    TexOp op = TexOp::kTex;
    if (vs_lod.k == kVReg) {
        lod = TexLod::kLod;
        s1v[n1++] = vs_lod;
    } else if (in.op == Op::kTxb || in.op == Op::kTxl) {
        Val l = src(in, 1, 0);
        if (in.op == Op::kTxl && !l.neg && l.k == kZero) {
            lod = TexLod::kZero;
        } else {
            lod = in.op == Op::kTxb && fp_ ? TexLod::kBias : TexLod::kLod;
            s1v[n1++] = l;
        }
    }
    const bool hw_txd = txd && !(t.cube || t.shadow || t.dim == TexHwDim::k3d || txd_args);
    if (hw_txd) { // s1 = (dPdx.x, dPdy.x, dPdx.y, dPdy.y)
        op = TexOp::kTxd, lod = TexLod::kAuto;
        for (uint8_t k = 0; k < t.nc; ++k) s1v[n1++] = dx[k], s1v[n1++] = dy[k];
        if (offs) s0v[n0++] = offw;
    }
    if (offs && !hw_txd) s1v[n1++] = offw;
    if (t.shadow) s1v[n1++] = dc;

    const Val a = tuple(s0v, n0), b = tuple(s1v, n1);
    if (gather) { // TLD4: four texels, or four compare results, of the component (OP_TXG)
        const uint32_t r = L_.vreg(popcount4(mask));
        const uint8_t comp = t.shadow ? 0 : static_cast<uint8_t>(src(in, 1, 0).v & 3);
        texinst(texop(TexOp::kTld4, kPh, R(a), R(b), unit, unit, mask, t.dim, t.shadow, TexLod::kAuto, false, comp), vr(r), a, b);
        finish(r, mask, false);
        return;
    }
    if (lodq) { // TMML: (s16 computed LOD, u16 accessed level) in 8.8 fixed point (NVC0LoweringPass::handleTXLQ)
        const uint32_t r = L_.vreg(2);
        texinst(texop(TexOp::kTmml, kPh, R(a), R(b), unit, unit, 0x3, t.dim, false, TexLod::kAuto), vr(r), a, b);
        uint32_t q[2];
        for (uint8_t k = 0; k < 2; ++k) {
            const uint32_t v = L_.vreg();
            if (k == 0) {
                emit(shl(kPh, kPh, IImm{16}), vr(v), vr(r, 0));
                emit(shr(kPh, kPh, IImm{16}, true), vr(v), vr(v));
            } else {
                emit(lop(kPh, LogicOp::kAnd, kPh, IImm{0xffff}), vr(v), vr(r, 1));
            }
            emit(i2f(kPh, kPh, true), vr(v), kZ, vr(v));
            q[k] = L_.vreg();
            op_fmul(q[k], vr(v), imm(f2u(1.0f / 256.0f)), false);
        }
        finish_with([&](uint8_t k) { return k < 2 ? vr(q[k ^ 1]) : kZ; }, 0x3, false);
        return;
    }
    const uint8_t hwmask = t.shadow ? 1 : mask;
    const uint32_t r = L_.vreg(popcount4(hwmask));
    texinst(texop(op, kPh, R(a), R(b), unit, unit, hwmask, t.dim, t.shadow, lod), vr(r), a, b);
    finish(r, hwmask, t.shadow);
}

// TXD by sampling each lane's coordinate with explicit quad derivatives, as NVC0LoweringPass::handleManualTXD
void Isel::tex_manual_txd(const Inst& in, const TexInfo& t, Val layer, const Val* crd_in, Val dc, const Val* dx,
                          const Val* dy, uint8_t mask, uint32_t* res) {
    constexpr uint8_t kQopMovAdd = 0xcc, kQopMovMovAddAdd = 0xf0; // QUADOP(MOV2, ADD, MOV2, ADD), (MOV2, MOV2, ADD, ADD)
    const uint8_t unit = hw_unit(in.unit), n = popcount4(mask);
    Val c0[3], ddx[3], ddy[3];
    for (uint8_t k = 0; k < t.nc; ++k) c0[k] = reg(crd_in[k], true), ddx[k] = reg(dx[k], true), ddy[k] = reg(dy[k], true);
    if (t.shadow) dc = reg(dc, true);
    if (t.array) layer = reg(layer, false);
    for (uint8_t k = 0; k < n; ++k) res[k] = L_.vreg();

    for (uint8_t l = 0; l < 4; ++l) {
        L_.put(quadon());
        Val arr = layer, ref = dc;
        if (l) {
            if (t.array) {
                arr = vr(L_.vreg());
                emit(quadop(kPh, R(layer), RZ, 0, l), arr, layer);
            }
            if (t.shadow) {
                ref = vr(L_.vreg());
                emit(quadop(kPh, R(dc), RZ, 0, l), ref, dc);
            }
        }
        Val crd[3];
        for (uint8_t k = 0; k < t.nc; ++k) {
            crd[k] = vr(L_.vreg());
            emit(quadop(kPh, R(c0[k]), RZ, 0, l), crd[k], c0[k]);
        }
        for (uint8_t k = 0; k < t.nc; ++k) emit(quadop(kPh, R(ddx[k]), kPh, kQopMovAdd, l), crd[k], ddx[k], crd[k]);
        for (uint8_t k = 0; k < t.nc; ++k) emit(quadop(kPh, R(ddy[k]), kPh, kQopMovMovAddAdd, l), crd[k], ddy[k], crd[k]);
        if (t.cube) {
            Val ab[3];
            for (uint8_t k = 0; k < 3; ++k) ab[k] = crd[k], ab[k].abs = true;
            const uint32_t mx = L_.vreg();
            op_fmnmx(mx, ab[0], ab[1], true, false);
            op_fmnmx(mx, ab[2], vr(mx), true, false);
            op_mufu(mx, Mufu::kRcp, vr(mx), false);
            for (uint8_t k = 0; k < 3; ++k) {
                const uint32_t v = L_.vreg();
                op_fmul(v, crd[k], vr(mx), false);
                crd[k] = vr(v);
            }
        }
        Val s0v[4];
        unsigned n0 = 0;
        if (t.array) s0v[n0++] = arr;
        for (uint8_t k = 0; k < t.nc; ++k) s0v[n0++] = crd[k];
        Val a = s0v[0];
        if (n0 > 1) {
            const uint32_t tv = L_.vreg(static_cast<uint8_t>(n0));
            for (unsigned k = 0; k < n0; ++k) mov_to(vr(tv, static_cast<uint8_t>(k)), s0v[k]);
            a = vr(tv);
        }
        // s1: constant texel offsets, then the reference
        Val b = t.shadow ? ref : kZ;
        if (has_tex_offset(in)) {
            const uint32_t tv = L_.vreg(static_cast<uint8_t>(t.shadow ? 2 : 1));
            mov_to(vr(tv, 0), imm(tex_offset_word(in.offset)));
            if (t.shadow) mov_to(vr(tv, 1), ref);
            b = vr(tv);
        }
        const uint32_t r = L_.vreg(n);
        const Insn bits = texop(TexOp::kTex, kPh, R(a), b.k == kVReg ? kPh : RZ, unit, unit, mask, t.dim, t.shadow, TexLod::kAuto, true);
        LInst& ti = emit(has_tex_offset(in) ? tex_offsets(bits) : bits, vr(r), a, b);
        ti.early_clobber = true;
        if (l) // broadcast lane 0's sample so the lane-masked move into lane l picks it up
            for (uint8_t k = 0; k < n; ++k) emit(quadop(kPh, kPh, RZ, 0, 0), vr(r, k), vr(r, k));
        L_.put(quadpop());
        for (uint8_t k = 0; k < n; ++k) {
            LInst& mv = emit(mov(kPh, kPh, static_cast<uint8_t>(1u << l)), vr(res[k]), kZ, vr(r, k));
            mv.partial = l != 0;
        }
    }
}

void Isel::flow(const Inst& in, size_t idx) {
    pnext_ = 0;
    switch (in.op) {
    case Op::kIf: {
        Cf c{Op::kIf, ssy_[idx] != 0, false, false, L_.label(), L_.label(), 0};
        Val x = src(in, 0, 0);
        x.neg = x.abs = false;
        const Pred p = pnew();
        op_isetp(p, Cmp::kEq, x, kZ, false);
        if (c.ssy) L_.put(ssy(0), Kind::kSsy, c.l_end);
        L_.put(with_pred(bra(0), p), Kind::kBra, c.l_else);
        cf_.push(c);
        break;
    }
    case Op::kElse: {
        Cf& c = cf_.back();
        c.has_else = true;
        if (c.ssy) L_.put(nop_sync(), Kind::kSync, c.l_end);
        else L_.put(bra(0), Kind::kBra, c.l_end);
        L_.place(c.l_else);
        break;
    }
    case Op::kEndIf: {
        const Cf c = cf_.back();
        cf_.pop();
        if (c.ssy) L_.put(nop_sync(), Kind::kSync, c.l_end);
        if (!c.has_else) {
            L_.place(c.l_else);
            if (c.ssy) L_.put(nop_sync(), Kind::kSync, c.l_end);
        }
        L_.place(c.l_end);
        break;
    }
    case Op::kLoop: { // PBK end; head: [PCNT head] (nv50_ir_from_nir visit(nir_loop))
        Cf c{Op::kLoop, false, pcnt_[idx] != 0, false, 0, L_.label(), L_.label()};
        L_.put(pbk(0), Kind::kPbk, c.l_end);
        L_.place(c.l_head);
        if (c.pcnt) L_.put(pcnt(0), Kind::kPcnt, c.l_head);
        cf_.push(c);
        break;
    }
    case Op::kEndLoop: { // a loop without continue jumps back (tryReplaceContWithBra)
        const Cf c = cf_.back();
        cf_.pop();
        if (c.pcnt) L_.put(cont(), Kind::kCont, c.l_head);
        else L_.put(bra(0), Kind::kBra, c.l_head);
        L_.place(c.l_end);
        break;
    }
    case Op::kBreak:
    case Op::kCont:
        for (size_t k = cf_.size(); k-- > 0;)
            if (cf_[k].op == Op::kLoop) {
                if (in.op == Op::kBreak) L_.put(brk(), Kind::kBrk, cf_[k].l_end);
                else L_.put(cont(), Kind::kCont, cf_[k].l_head);
                break;
            }
        break;
    case Op::kKill:
        if (in.src[0].file == File::kNone) {
            L_.put(kil());
        } else {
            Val x = src(in, 0, 0);
            x.neg = x.abs = false;
            const Pred p = pnew();
            op_isetp(p, Cmp::kNe, x, kZ, false);
            L_.put(kil(p));
        }
        break;
    case Op::kRet: exit_seq(); break;
    case Op::kEmit:
    case Op::kEndPrim: gs_out_op(in.unit, in.op == Op::kEmit); break;
    case Op::kBarrier: // shared and global memory written before are visible to the block after it
        L_.put(membar(0));
        L_.put(bar_sync());
        break;
    case Op::kMemBar: L_.put(membar(1)); break;
    default: break;
    }
}

// ---- compute: system values, storage buffers, shared memory, atomics (Mesa nvc0 lowering of compute) ----

// S2R system registers; global id and local index from the static block size
void Isel::cs_entry() {
    const uint32_t* ls = m_.local_size;
    auto sreg = [&](SReg base, uint8_t c) {
        const uint32_t v = L_.vreg();
        emit(s2r(kPh, static_cast<SReg>(uint8_t(base) + c)), vr(v));
        return vr(v);
    };
    for (uint32_t i = 0; i < m_.inputs.size(); ++i) {
        const Io& io = m_.inputs[i];
        for (uint8_t c = 0; c < 4; ++c) {
            if (!(in_read_[i] & (1u << c))) continue;
            Val v = kZ;
            switch (io.sem) {
            case Sem::kLocalId: if (c < 3) v = sreg(SReg::kTidX, c); break;
            case Sem::kGroupId: if (c < 3) v = sreg(SReg::kCtaIdX, c); break;
            case Sem::kNumGroups: if (c < 3) v = sreg(SReg::kNctaIdX, c); break;
            case Sem::kGlobalId:
                if (c < 3) {
                    const Val g = sreg(SReg::kCtaIdX, c), t = sreg(SReg::kTidX, c);
                    v = vr(L_.vreg());
                    emit(imul(kPh, kPh, IImm{ls[c]}), v, g);
                    emit(iadd(kPh, kPh, kPh), v, v, t);
                }
                break;
            case Sem::kLocalIndex:
                if (c == 0) {
                    v = sreg(SReg::kTidX, 0);
                    if (ls[1] * ls[2] > 1) {
                        const Val y = sreg(SReg::kTidY, 0), z = sreg(SReg::kTidZ, 0), t = vr(L_.vreg());
                        emit(imul(kPh, kPh, IImm{ls[1]}), t, z);
                        emit(iadd(kPh, kPh, kPh), t, t, y);
                        emit(imul(kPh, kPh, IImm{ls[0]}), t, t);
                        emit(iadd(kPh, kPh, kPh), t, t, v);
                        v = t;
                    }
                }
                break;
            default: fail("unsupported compute input semantic"); return;
            }
            if (v.k == kZero) mov_to(v = vr(L_.vreg()), kZ);
            inv_[i * 4 + c] = v.v;
        }
    }
}

// u64 address of byte off in storage buffer b: the low word carries into the high one
Val Isel::buf_addr(uint8_t b, const Val& off) {
    const uint32_t pr = L_.vreg(2);
    const uint16_t info = static_cast<uint16_t>(kSm20BufInfo + 16 * b);
    emit(iadd_cc(kPh, R(off), CBuf{0, info}), vr(pr, 0), off);
    emit(iadd_x(kPh, RZ, CBuf{0, static_cast<uint16_t>(info + 4)}), vr(pr, 1));
    p_.cbuf_mask |= 1;
    return vr(pr);
}

// Predicate: the dword at off + add lies in the accessible bytes of buffer b
Pred Isel::buf_check(uint8_t b, const Val& off, uint32_t add) {
    Val t = off;
    if (add) {
        t = vr(L_.vreg());
        emit(iadd(kPh, R(off), IImm{add}), t, off);
    }
    const Pred p = pnew();
    emit(isetp(p, Cmp::kLt, R(t), CBuf{0, static_cast<uint16_t>(kSm20BufInfo + 16 * b + 8)}, false), kZ, t, kZ, kZ, 0);
    return p;
}

void Isel::mem(const Inst& in) {
    const bool g = in.op == Op::kLdG || in.op == Op::kStG || in.op == Op::kAtomG;
    if (in.op == Op::kLdImg || in.op == Op::kStImg || in.op == Op::kAtomImg) return image(in);
    if (!g && !cs_) return void(fail("internal: shared memory outside compute"));
    if (in.op == Op::kAtomS) return atom_shared(in);
    Val off = src(in, 0, 0);
    off.neg = off.abs = false;
    off = reg(off, false);
    const Val addr = g ? buf_addr(in.unit, off) : kZ;
    uint32_t res[4] = {kNoV, kNoV, kNoV, kNoV};
    if (in.op == Op::kLdG || in.op == Op::kLdS) {
        for (uint8_t c = 0; c < 4; ++c) {
            if (!(in.dst.mask & (1u << c))) continue;
            res[c] = L_.vreg();
            if (!g) {
                emit(lds(kPh, R(off), 4u * c), vr(res[c]), off);
                continue;
            }
            const Pred p = buf_check(in.unit, off, 4u * c);
            mov_to(vr(res[c]), kZ);
            emitp(ldg(kPh, kPh, 4u * c, true), p, vr(res[c]), addr);
        }
        for (uint8_t c = 0; c < 4; ++c)
            if (res[c] != kNoV) commit(in, c, res[c]);
        return;
    }
    if (in.op == Op::kStG || in.op == Op::kStS) {
        for (uint8_t c = 0; c < 4; ++c) {
            if (!(in.dst.mask & (1u << c))) continue;
            Val v = src(in, 1, c);
            v.neg = v.abs = false; // stores move bits
            v = reg(v, false);
            if (!g) {
                emit(sts(R(off), 4u * c, R(v)), v, off, kZ, kZ, 0);
                continue;
            }
            const Pred p = buf_check(in.unit, off, 4u * c);
            emit(with_pred(stg(kPh, 4u * c, R(v), true), p), v, addr, kZ, kZ, 0);
        }
        pnext_ = 0;
        return;
    }
    // AtomG: the old value; outside the buffer nothing changes and the result is 0
    using gpu::shader::AtomOp;
    AtomHw op = AtomHw::kAdd;
    bool sgn = false;
    switch (in.atom) {
    case AtomOp::kAdd: op = AtomHw::kAdd; break;
    case AtomOp::kIMin: op = AtomHw::kMin, sgn = true; break;
    case AtomOp::kIMax: op = AtomHw::kMax, sgn = true; break;
    case AtomOp::kUMin: op = AtomHw::kMin; break;
    case AtomOp::kUMax: op = AtomHw::kMax; break;
    case AtomOp::kAnd: op = AtomHw::kAnd; break;
    case AtomOp::kOr: op = AtomHw::kOr; break;
    case AtomOp::kXor: op = AtomHw::kXor; break;
    case AtomOp::kXchg: op = AtomHw::kExch; break;
    case AtomOp::kCmpXchg: op = AtomHw::kCas; break;
    }
    auto operand = [&](int s) {
        Val v = src(in, s, 0);
        v.neg = v.abs = false;
        return v;
    };
    const bool cas = op == AtomHw::kCas;
    Val data;
    if (cas) { // the comparand, then the new value in the next register
        const uint32_t pr = L_.vreg(2);
        mov_to(vr(pr, 0), operand(2));
        mov_to(vr(pr, 1), operand(1));
        data = vr(pr);
    } else {
        data = reg(operand(1), false);
    }
    const uint32_t d = L_.vreg();
    const Pred p = buf_check(in.unit, off, 0);
    mov_to(vr(d), kZ);
    LInst& a = emit(with_pred(atomg(op, kPh, kPh, 0, cas ? Reg{0} : R(data), true, sgn, cas ? Reg{1} : RZ), p), vr(d), addr, data,
                    cas ? vr(data.v, 1) : kZ);
    a.pos[0] = 43, a.pos[2] = 14;
    if (in.dst.mask & 1) commit(in, 0, d);
    pnext_ = 0;
}

// Shared atomics: lock the word (LDSLK), store the result and unlock (STSUL), retry while the lock was taken
// (NVC0LoweringPass::handleSharedATOM); the lanes join after the loop
void Isel::atom_shared(const Inst& in) {
    using gpu::shader::AtomOp;
    auto operand = [&](int s) {
        Val v = src(in, s, 0);
        v.neg = v.abs = false;
        return reg(v, false);
    };
    const Val addr = operand(0), v = operand(1);
    const Val cmp = in.atom == AtomOp::kCmpXchg ? operand(2) : kZ;
    const Val old = vr(L_.vreg()), nw = vr(L_.vreg());
    const uint32_t l_loop = L_.label(), l_end = L_.label();
    L_.put(ssy(0), Kind::kSsy, l_end);
    L_.place(l_loop);
    const Pred p = pnew();
    emit(ldslk(kPh, p, R(addr), 0), old, addr);
    switch (in.atom) {
    case AtomOp::kAdd: emitp(iadd(kPh, kPh, R(v)), p, nw, old, v); break;
    case AtomOp::kIMin: emitp(imnmx(kPh, kPh, R(v), false, true), p, nw, old, v); break;
    case AtomOp::kIMax: emitp(imnmx(kPh, kPh, R(v), true, true), p, nw, old, v); break;
    case AtomOp::kUMin: emitp(imnmx(kPh, kPh, R(v), false, false), p, nw, old, v); break;
    case AtomOp::kUMax: emitp(imnmx(kPh, kPh, R(v), true, false), p, nw, old, v); break;
    case AtomOp::kAnd: emitp(lop(kPh, LogicOp::kAnd, kPh, R(v)), p, nw, old, v); break;
    case AtomOp::kOr: emitp(lop(kPh, LogicOp::kOr, kPh, R(v)), p, nw, old, v); break;
    case AtomOp::kXor: emitp(lop(kPh, LogicOp::kXor, kPh, R(v)), p, nw, old, v); break;
    case AtomOp::kXchg: emitp(mov(kPh, R(v)), p, nw, kZ, v); break;
    case AtomOp::kCmpXchg: {
        const Pred q = pnew();
        emit(with_pred(isetp(q, Cmp::kEq, kPh, R(cmp), false), p), kZ, old, cmp, kZ, 0);
        emitp(selp(kPh, R(v), kPh, q), p, nw, v, old);
        break;
    }
    }
    emit(with_pred(stsul(R(addr), 0, kPh), p), nw, addr, kZ, kZ, 0);
    L_.put(with_pred(bra(0), Pred{p.n, true}), Kind::kBra, l_loop);
    L_.put(nop_sync(), Kind::kSync, l_end);
    L_.place(l_end);
    if (in.dst.mask & 1) commit(in, 0, old.v);
    pnext_ = 0;
}

// ---- storage images (NVC0LoweringPass::handleSurfaceOpNVC0 / processSurfaceCoordsNVC0, own address math) ----

// sRGB transfer function on a register: decode (encoded unorm to linear) or encode (linear clamped to [0, 1])
Val Isel::srgb(Val x, bool encode) {
    if (encode) {
        const uint32_t t = L_.vreg();
        sat_to(t, x);
        x = vr(t);
    }
    const uint32_t lo = L_.vreg(), l = L_.vreg(), mm = L_.vreg(), e = L_.vreg(), r = L_.vreg();
    op_fmul(lo, x, imm(f2u(encode ? 12.92f : 1.0f / 12.92f)), false);
    if (encode) {
        op_mufu(l, Mufu::kLg2, x, false);
        op_fmul(mm, vr(l), imm(f2u(1.0f / 2.4f)), false);
    } else {
        const uint32_t t = L_.vreg();
        op_ffma(t, x, imm(f2u(1.0f / 1.055f)), imm(f2u(0.055f / 1.055f)), false);
        op_mufu(l, Mufu::kLg2, vr(t), false);
        op_fmul(mm, vr(l), imm(f2u(2.4f)), false);
    }
    op_rro_mufu(e, Mufu::kEx2, vr(mm), false);
    Val hi = vr(e);
    if (encode) {
        const uint32_t t = L_.vreg();
        op_ffma(t, vr(e), imm(f2u(1.055f)), imm(f2u(-0.055f)), false);
        hi = vr(t);
    }
    const uint8_t p0 = pnext_; // the predicate dies here
    const Pred p = pnew();
    op_fsetp(p, Cmp::kGt, x, imm(f2u(encode ? 0.0031308f : 0.04045f)));
    emit(selp(kPh, kPh, kPh, p), vr(r), hi, vr(lo));
    pnext_ = p0;
    return vr(r);
}

// Memory component m of a texel in the raw words as a float / integer result (Mesa convertSurfaceFormat)
Val Isel::img_unpack(const nv::ImgFmt& f, uint32_t raw, uint8_t m) {
    uint32_t o = 0;
    for (uint8_t i = 0; i < m; ++i) o += f.bits[i];
    const uint32_t b = f.bits[m], sh = o % 32;
    const Val w = vr(raw, static_cast<uint8_t>(o / 32));
    if (b == 32) return w;
    const Val e = vr(L_.vreg());
    if (f.kind == nv::kImgSint || f.kind == nv::kImgSnorm) { // sign extended field
        const Val t = vr(L_.vreg());
        emit(shl(kPh, kPh, IImm{32 - sh - b}), t, w);
        emit(shr(kPh, kPh, IImm{32 - b}, true), e, t);
    } else {
        Val t = w;
        if (sh) emit(shr(kPh, kPh, IImm{sh}, false), t = vr(L_.vreg()), w);
        if (sh + b < 32) emit(lop(kPh, LogicOp::kAnd, kPh, IImm{(1u << b) - 1}), e, t);
        else mov_to(e, t);
    }
    const uint32_t r = L_.vreg();
    switch (f.kind) {
    case nv::kImgUnorm: {
        const uint32_t t = L_.vreg();
        emit(i2f(kPh, kPh, false), vr(t), kZ, e);
        op_fmul(r, vr(t), imm(f2u(1.0f / static_cast<float>((1u << b) - 1))), false);
        return vr(r);
    }
    case nv::kImgSnorm: {
        const uint32_t t = L_.vreg(), s = L_.vreg();
        emit(i2f(kPh, kPh, true), vr(t), kZ, e);
        op_fmul(s, vr(t), imm(f2u(1.0f / static_cast<float>((1u << (b - 1)) - 1))), false);
        op_fmnmx(r, vr(s), imm(f2u(-1.0f)), true, false);
        return vr(r);
    }
    case nv::kImgFloat: { // halves; unsigned 11 / 10-bit floats with exponent and mantissa moved to the half position
        Val h = e;
        if (b != 16) emit(shl(kPh, kPh, IImm{15 - b}), h = vr(L_.vreg()), e);
        emit(f2f_from_half(kPh, kPh), vr(r), kZ, h);
        return vr(r);
    }
    default: return e;
    }
}

// Image k is slot k: SULD.B raw loads converted here, SUST.P stores converted by the slot's rt format, atomics on
// the SULEA address; the bounds predicate is explicit (the hardware out-of-range mode is not relied on).
// Buffers and img_global images use LD / ST / ATOM on the computed address instead.
void Isel::image(const Inst& in) {
    using gpu::shader::AtomOp;
    const Sm20Image& key = o_.images[in.unit];
    const bool buffer = in.target == TexTarget::kBuffer, global = o_.img_global || buffer;
    const nv::ImgFmt& f = key.fmt;
    const bool st = in.op == Op::kStImg, atom = in.op == Op::kAtomImg, alias = aliases(in);
    const uint32_t bytes = f.bytes(), nc = f.comps();
    const bool atom_ok = bytes == 4 && nc == 1 &&
                         (f.kind == nv::kImgUint || f.kind == nv::kImgSint || (f.kind == nv::kImgFloat && in.atom == AtomOp::kXchg));
    uint32_t res[4] = {kNoV, kNoV, kNoV, kNoV};
    auto finish = [&]() {
        for (uint8_t c = 0; c < 4; ++c)
            if (res[c] != kNoV) commit(in, c, res[c]);
        pnext_ = 0;
    };
    if (!f.bits[0] || (atom && !atom_ok)) { // unbound: loads 0, nothing stored; atomics of other formats as gpu::sw
        if (!st)
            for (uint8_t c = 0; c < 4; ++c)
                if (in.dst.mask & (1u << c)) mov_to(vr(res[c] = res_vreg(in, c, alias)), kZ);
        return finish();
    }
    if (bytes > 16 || (bytes & (bytes - 1))) return void(fail("internal: image texel size"));
    auto operand = [&](int s, uint8_t c) {
        Val v = src(in, s, c);
        v.neg = v.abs = false;
        return reg(v, false);
    };
    // sources first: relative temp reads emit code
    Val val = kZ, data = kZ;
    if (st) { // slots: the four components in a tuple with sRGB encoded here, the slot has the linear format;
              // global: the packed texel words
        Val v[4];
        for (uint8_t c = 0; c < 4; ++c) v[c] = operand(1, c);
        if (f.srgb)
            for (uint8_t c = 0; c < 3; ++c) v[c] = srgb(v[c], true);
        if (global) {
            val = img_pack(f, v);
        } else {
            val = vr(L_.vreg(4));
            for (uint8_t c = 0; c < 4; ++c) mov_to(vr(val.v, c), v[c]);
        }
    }
    if (atom) {
        if (in.atom == AtomOp::kCmpXchg) { // the comparand, then the new value in the next register
            data = vr(L_.vreg(2));
            mov_to(vr(data.v, 0), operand(2, 0));
            mov_to(vr(data.v, 1), operand(1, 0));
        } else {
            data = operand(1, 0);
        }
    }
    const TexTarget tt = in.target;
    const Val x = operand(0, 0);
    Val y = kZ, z = kZ;
    bool has_y = false, has_z = false;
    switch (tt) { // as gpu::sw texel()
    case TexTarget::k1D: case TexTarget::kBuffer: break;
    case TexTarget::k1DArray: z = operand(0, 1), has_z = true; break;
    case TexTarget::k2D: case TexTarget::kRect: y = operand(0, 1), has_y = true; break;
    default: y = operand(0, 1), z = operand(0, 2), has_y = has_z = true; break;
    }
    const uint32_t k = static_cast<uint32_t>(__builtin_popcount(p_.img_units & ((1u << in.unit) - 1)));
    const uint16_t ib = static_cast<uint16_t>(kSm20ImgInfo + kSm20ImgInfoStride * k);
    const bool l3d = key.l3d || tt == TexTarget::k3D;
    p_.cbuf_mask |= 1;

    // in bounds: x < width, y < height, layer / slice < layers (unsigned)
    const Pred p = pnew();
    emit(isetp(p, Cmp::kLt, R(x), CBuf{0, ib}, false), kZ, x, kZ, kZ, 0);
    if (has_y) emit(isetp(p, Cmp::kLt, R(y), CBuf{0, static_cast<uint16_t>(ib + 4)}, false, p), kZ, y, kZ, kZ, 0);
    if (has_z) emit(isetp(p, Cmp::kLt, R(z), CBuf{0, static_cast<uint16_t>(ib + 8)}, false, p), kZ, z, kZ, kZ, 0);

    const uint32_t lb = static_cast<uint32_t>(__builtin_ctz(bytes));
    const MemType mt = bytes == 1 ? MemType::kU8 : bytes == 2 ? MemType::kU16 : bytes == 4 ? MemType::kB32 : bytes == 8 ? MemType::kB64 : MemType::kB128;
    Val ct = kZ, gaddr = kZ;
    SuDim dim = SuDim::k1d;
    if (global) {
        gaddr = img_addr(ib, x, y, z, has_y, has_z, l3d, lb, buffer);
    } else {
        // slot coordinates: loads and atomics address bytes in x, stores texels
        Val hx = x;
        if (!st && lb) emit(shl(kPh, kPh, IImm{lb}), hx = vr(L_.vreg()), x);
        Val c[3] = {hx, kZ, kZ};
        uint8_t n = 1;
        if (l3d) {
            // z blocks side by side: x' = x within the GOB row + ((x GOB << tz) + z within the block) GOBs,
            // y' = y + (z block) * (rows of the level); tz from c[0], the GOB width in x units from the format
            const uint32_t tx = st ? 6 - lb : 6;
            const CBuf tz{0, static_cast<uint16_t>(ib + 20)};
            Val zz = vr(L_.vreg());
            if (has_z) emit(iadd(kPh, R(z), CBuf{0, static_cast<uint16_t>(ib + 16)}), zz, z);
            else mov_to(zz, cbv(0, ib + 16));
            const Val zt = vr(L_.vreg()), zb = vr(L_.vreg()), zi = vr(L_.vreg()), q = vr(L_.vreg()), xm = vr(L_.vreg());
            emit(shr(kPh, kPh, tz, false), zt, zz);
            emit(shl(kPh, kPh, tz), zb, zt);
            emit(iadd(kPh, kPh, kPh, false, true), zi, zz, zb);
            emit(shr(kPh, R(hx), IImm{tx}, false), q, hx);
            emit(shl(kPh, kPh, tz), q, q);
            emit(iadd(kPh, kPh, kPh), q, q, zi);
            emit(shl(kPh, kPh, IImm{tx}), q, q);
            emit(lop(kPh, LogicOp::kAnd, R(hx), IImm{(1u << tx) - 1}), xm, hx);
            c[0] = vr(L_.vreg());
            emit(lop(kPh, LogicOp::kOr, kPh, kPh), c[0], q, xm);
            c[1] = vr(L_.vreg());
            emit(imul(kPh, kPh, CBuf{0, static_cast<uint16_t>(ib + 24)}), c[1], zt);
            if (has_y) emit(iadd(kPh, kPh, R(y)), c[1], c[1], y);
            n = 2, dim = SuDim::k2d;
        } else if (has_z) { // arrays and cubes: e2d with the layer as 256-byte units of the layer stride
            c[1] = y;
            c[2] = vr(L_.vreg());
            emit(imul(kPh, R(z), CBuf{0, static_cast<uint16_t>(ib + 12)}), c[2], z);
            n = 3, dim = SuDim::kE2d;
        } else if (has_y) {
            c[1] = y, n = 2, dim = SuDim::k2d;
        }
        ct = c[0];
        if (n > 1 || ct.k != kVReg) {
            ct = vr(L_.vreg(n));
            for (uint8_t i = 0; i < n; ++i) mov_to(vr(ct.v, i), c[i]);
        }
    }
    const uint8_t slot = static_cast<uint8_t>(k);

    if (st) {
        if (global) emit(with_pred(stg(kPh, 0, kPh, true, mt), p), val, gaddr, kZ, kZ, 0);
        else emit(with_pred(sust_p(kPh, 0xf, slot, dim, kPh), p), val, ct, kZ, kZ, 0);
        return finish();
    }
    if (atom) {
        using gpu::shader::AtomOp;
        AtomHw op = AtomHw::kAdd;
        bool sgn = false;
        switch (in.atom) {
        case AtomOp::kAdd: op = AtomHw::kAdd; break;
        case AtomOp::kIMin: op = AtomHw::kMin, sgn = true; break;
        case AtomOp::kIMax: op = AtomHw::kMax, sgn = true; break;
        case AtomOp::kUMin: op = AtomHw::kMin; break;
        case AtomOp::kUMax: op = AtomHw::kMax; break;
        case AtomOp::kAnd: op = AtomHw::kAnd; break;
        case AtomOp::kOr: op = AtomHw::kOr; break;
        case AtomOp::kXor: op = AtomHw::kXor; break;
        case AtomOp::kXchg: op = AtomHw::kExch; break;
        case AtomOp::kCmpXchg: op = AtomHw::kCas; break;
        }
        const bool cas = op == AtomHw::kCas;
        Val addr = gaddr;
        if (!global) {
            addr = vr(L_.vreg(2));
            for (uint8_t w = 0; w < 2; ++w) mov_to(vr(addr.v, w), kZ);
            emit(with_pred(sulea(kPh, MemType::kB32, slot, dim, kPh), p), addr, ct); // as Mesa, only in bounds
        }
        const uint32_t d = L_.vreg();
        mov_to(vr(d), kZ);
        LInst& a = emit(with_pred(atomg(op, kPh, kPh, 0, cas ? Reg{0} : R(data), true, sgn, cas ? Reg{1} : RZ), p), vr(d), addr,
                        data, cas ? vr(data.v, 1) : kZ);
        a.pos[0] = 43, a.pos[2] = 14;
        if (in.dst.mask & 1) res[0] = d;
        for (uint8_t i = 1; i < 4; ++i)
            if (in.dst.mask & (1u << i)) mov_to(vr(res[i] = res_vreg(in, i, alias)), kZ);
        return finish();
    }

    // loads: the raw words (0 outside), then the components
    const uint32_t words = bytes < 4 ? 1 : bytes / 4;
    const uint32_t raw = L_.vreg(static_cast<uint8_t>(words));
    for (uint8_t w = 0; w < words; ++w) mov_to(vr(raw, w), kZ);
    LInst& ld = global ? emit(with_pred(ldg(kPh, kPh, 0, true, mt), p), vr(raw), gaddr)
                              : emit(with_pred(suld_b(kPh, mt, slot, dim, kPh), p), vr(raw), ct);
    ld.early_clobber = true;
    const bool flt = f.kind == nv::kImgUnorm || f.kind == nv::kImgSnorm || f.kind == nv::kImgFloat;
    for (uint8_t ch = 0; ch < 4; ++ch) {
        if (!(in.dst.mask & (1u << ch))) continue;
        const uint8_t m = f.bgra && ch != 3 ? static_cast<uint8_t>(2 - ch) : ch;
        res[ch] = res_vreg(in, ch, alias);
        if (m < nc) {
            Val u = img_unpack(f, raw, m);
            if (f.srgb && ch != 3) u = srgb(u, false);
            mov_to(vr(res[ch]), u);
        } else {
            mov_to(vr(res[ch]), ch == 3 ? imm(flt ? f2u(1.0f) : 1u) : kZ);
        }
    }
    finish();
}

// Global image path: u64 address of texel (x, y, z) in the block-linear VM view (GF100 GOB 64 bytes x 8 rows,
// blocks of 2^ty GOB rows and 2^tz slices); offsets fit 32 bits (img_slot refuses larger layouts)
Val Isel::img_addr(uint16_t ib, Val x, Val y, Val z, bool has_y, bool has_z, bool l3d, uint32_t lb, bool linear) {
    auto cb = [&](uint32_t w) { return CBuf{0, static_cast<uint16_t>(ib + 4 * w)}; };
    const Val xb = vr(L_.vreg()), off = vr(L_.vreg()), t = vr(L_.vreg());
    if (lb) emit(shl(kPh, R(x), IImm{lb}), xb, x);
    else mov_to(xb, x);
    if (linear) { // buffers: texel x at x * bytes
        const uint32_t pr = L_.vreg(2);
        emit(iadd_cc(kPh, kPh, cb(8)), vr(pr, 0), xb);
        emit(iadd_x(kPh, RZ, cb(9)), vr(pr, 1));
        return vr(pr);
    }
    emit(lop(kPh, LogicOp::kAnd, kPh, IImm{63}), off, xb);
    emit(shr(kPh, kPh, IImm{6}, false), t, xb); // GOB column, blocks of (9 + ty + tz) address bits
    emit(shl(kPh, kPh, cb(13)), t, t);
    emit(iadd(kPh, kPh, kPh), off, off, t);
    if (has_y) {
        const Val g = vr(L_.vreg()), yb = vr(L_.vreg()), u = vr(L_.vreg());
        emit(lop(kPh, LogicOp::kAnd, R(y), IImm{7}), u, y);
        emit(shl(kPh, kPh, IImm{6}), u, u);
        emit(iadd(kPh, kPh, kPh), off, off, u);
        emit(shr(kPh, R(y), IImm{3}, false), g, y);
        emit(shr(kPh, kPh, cb(7), false), yb, g); // block row
        emit(shl(kPh, kPh, cb(7)), u, yb);
        emit(iadd(kPh, kPh, kPh, false, true), u, g, u); // GOB row in the block
        emit(shl(kPh, kPh, IImm{9}), u, u);
        emit(iadd(kPh, kPh, kPh), off, off, u);
        emit(imul(kPh, kPh, cb(10)), u, yb);
        emit(iadd(kPh, kPh, kPh), off, off, u);
    }
    if (l3d) { // slice z + first z: z block row and slice in the block
        const Val zz = vr(L_.vreg()), zb = vr(L_.vreg()), u = vr(L_.vreg());
        if (has_z) emit(iadd(kPh, R(z), cb(4)), zz, z);
        else mov_to(zz, cbv(0, ib + 16));
        emit(shr(kPh, kPh, cb(5), false), zb, zz);
        emit(shl(kPh, kPh, cb(5)), u, zb);
        emit(iadd(kPh, kPh, kPh, false, true), u, zz, u);
        emit(shl(kPh, kPh, cb(12)), u, u);
        emit(iadd(kPh, kPh, kPh), off, off, u);
        emit(imul(kPh, kPh, cb(11)), u, zb);
        emit(iadd(kPh, kPh, kPh), off, off, u);
    } else if (has_z) { // layers
        const Val u = vr(L_.vreg());
        emit(imul(kPh, R(z), cb(11)), u, z);
        emit(iadd(kPh, kPh, kPh), off, off, u);
    }
    const uint32_t pr = L_.vreg(2);
    emit(iadd_cc(kPh, kPh, cb(8)), vr(pr, 0), off);
    emit(iadd_x(kPh, RZ, cb(9)), vr(pr, 1));
    return vr(pr);
}

// Exact round to nearest of sat(x) * max (gpu::sw unorm): FFMA and truncation, minus one where the fused
// residual sat(x) * max + 0.5 - t is negative
Val Isel::pack_unorm(Val x, uint32_t max) {
    const uint32_t c = L_.vreg(), t = L_.vreg(), ti = L_.vreg(), tf = L_.vreg(), h = L_.vreg(), r = L_.vreg();
    sat_to(c, reg(x, true));
    op_ffma(t, vr(c), imm(f2u(static_cast<float>(max))), imm(f2u(0.5f)), false);
    emit(f2i(kPh, kPh, false, Rnd::kZ, kF), vr(ti), kZ, vr(t));
    emit(i2f(kPh, kPh, false), vr(tf), kZ, vr(ti));
    emit(fadd(kPh, kPh, FImm{f2u(0.5f)}, Mod::kNegA | kF), vr(h), vr(tf));
    op_ffma(r, vr(c), imm(f2u(static_cast<float>(max))), vr(h), false);
    const uint8_t p0 = pnext_;
    const Pred p = pnew();
    op_fsetp(p, Cmp::kLt, vr(r), kZ);
    emitp(iadd(kPh, kPh, IImm{0xffffffffu}), p, vr(ti), vr(ti));
    pnext_ = p0;
    return vr(ti);
}

// gpu::sw PxNorm signed: floor(clamp(x, -1, 1) * max + 0.5) in single precision, low bits
Val Isel::pack_snorm(Val x, uint32_t max, uint32_t bits) {
    const uint32_t lo = L_.vreg(), cl = L_.vreg(), m = L_.vreg(), a = L_.vreg(), i = L_.vreg();
    op_fmnmx(lo, reg(x, true), imm(f2u(1.0f)), false, false);
    op_fmnmx(cl, vr(lo), imm(f2u(-1.0f)), true, false);
    op_fmul(m, vr(cl), imm(f2u(static_cast<float>(max))), false);
    op_fadd(a, vr(m), imm(f2u(0.5f)), false);
    emit(f2i(kPh, kPh, true, Rnd::kM, kF), vr(i), kZ, vr(a));
    if (bits < 32) emit(lop(kPh, LogicOp::kAnd, kPh, IImm{(1u << bits) - 1}), vr(i), vr(i));
    return vr(i);
}

// gpu::sw f2uf<M>: unsigned small float with a 5-bit exponent, nearest even, saturating; negative 0, NaN max + 2
Val Isel::pack_ufloat(Val x, uint32_t mb) {
    const uint32_t max = (31u << mb) - 1u;
    const Val v = reg(x, false), ax = vr(L_.vreg()), e = vr(L_.vreg()), mant = vr(L_.vreg()), vv = vr(L_.vreg());
    const Val sh = vr(L_.vreg()), r = vr(L_.vreg()), h = vr(L_.vreg()), n = vr(L_.vreg());
    const uint8_t p0 = pnext_;
    emit(lop(kPh, LogicOp::kAnd, R(v), IImm{0x7fffffffu}), ax, v);
    emit(shr(kPh, kPh, IImm{23}, false), e, ax);
    emit(lop(kPh, LogicOp::kAnd, kPh, IImm{0x7fffffu}), mant, ax);
    emit(lop(kPh, LogicOp::kOr, kPh, IImm{0x800000u}), mant, mant);
    emit(iadd(kPh, kPh, IImm{0u - (112u << 23)}), vv, ax);
    const Pred pd = pnew();
    emit(isetp(pd, Cmp::kLt, kPh, IImm{113}, false), kZ, e);
    emit(selp(kPh, kPh, kPh, pd), vv, mant, vv); // denormal: the mantissa with its implicit one
    emit(iadd(kPh, kPh, IImm{136u - mb}, true), sh, e); // shift max(23 - M, 136 - M - e), at most 31
    emit(imnmx(kPh, kPh, IImm{23u - mb}, true, true), sh, sh);
    emit(imnmx(kPh, kPh, IImm{31}, false, true), sh, sh);
    emit(shr(kPh, kPh, kPh, false), r, vv, sh); // nearest even: + half - 1 + lsb, then shift
    emit(lop(kPh, LogicOp::kAnd, kPh, IImm{1}), r, r);
    emit(iadd(kPh, kPh, kPh), n, vv, r);
    mov_to(h, imm(1));
    emit(shl(kPh, kPh, kPh), h, h, sh);
    emit(shr(kPh, kPh, IImm{1}, false), h, h);
    emit(iadd(kPh, kPh, kPh), n, n, h);
    emit(iadd(kPh, kPh, IImm{0xffffffffu}), n, n);
    emit(shr(kPh, kPh, kPh, false), n, n, sh);
    emit(imnmx(kPh, kPh, IImm{max}, false, false), n, n);
    const Pred q = pnew();
    const Val inf = vr(L_.vreg());
    mov_to(inf, imm(0x7f800000u));
    emit(isetp(q, Cmp::kEq, kPh, kPh, false), kZ, ax, inf);
    emitp(mov(kPh, IImm{max + 1}), q, n);
    emit(isetp(q, Cmp::kLt, R(v), IImm{0}, true), kZ, v);
    emitp(mov(kPh, RZ), q, n);
    emit(isetp(q, Cmp::kGt, kPh, kPh, false), kZ, ax, inf);
    emitp(mov(kPh, IImm{max + 2}), q, n);
    pnext_ = p0;
    return n;
}

// Texel words of the four channel values (sRGB already encoded) as the gpu::sw pack functions store them
Val Isel::img_pack(const nv::ImgFmt& f, const Val* v) {
    const uint32_t bytes = f.bytes(), nc = f.comps(), words = bytes < 4 ? 1 : bytes / 4;
    const uint32_t raw = L_.vreg(static_cast<uint8_t>(words));
    bool init[4] = {};
    uint32_t o = 0;
    for (uint8_t m = 0; m < nc; ++m) {
        const uint32_t b = f.bits[m], sh = o % 32, w = o / 32;
        o += b;
        const Val x = v[f.bgra && m != 3 ? 2 - m : m];
        Val e;
        switch (f.kind) {
        case nv::kImgUnorm: e = pack_unorm(x, b == 32 ? 0xffffffffu : (1u << b) - 1); break;
        case nv::kImgSnorm: e = pack_snorm(x, (1u << (b - 1)) - 1, b); break;
        case nv::kImgFloat:
            if (b == 32) {
                e = reg(x, false);
            } else if (b == 16) {
                e = vr(L_.vreg());
                emit(f2f_to_half(kPh, kPh), e, kZ, reg(x, false));
                emit(lop(kPh, LogicOp::kAnd, kPh, IImm{0xffff}), e, e);
            } else {
                e = pack_ufloat(x, b - 5);
            }
            break;
        default: // integers keep their low bits
            e = reg(x, false);
            if (b < 32) {
                const Val t = vr(L_.vreg());
                emit(lop(kPh, LogicOp::kAnd, R(e), IImm{(1u << b) - 1}), t, e);
                e = t;
            }
            break;
        }
        if (sh) {
            const Val t = vr(L_.vreg());
            emit(shl(kPh, R(e), IImm{sh}), t, e);
            e = t;
        }
        if (!init[w]) mov_to(vr(raw, static_cast<uint8_t>(w)), e), init[w] = true;
        else emit(lop(kPh, LogicOp::kOr, kPh, R(e)), vr(raw, static_cast<uint8_t>(w)), vr(raw, static_cast<uint8_t>(w)), e);
    }
    return vr(raw);
}

const char* Isel::run() {
    fp_ = m_.stage == Stage::kFragment;
    cs_ = m_.stage == Stage::kCompute;
    gs_ = m_.stage == Stage::kGeometry;
    if (m_.stage == Stage::kTessCtrl || m_.stage == Stage::kTessEval) return "tessellation programs are not implemented";
    sph_.stage = m_.stage;
    if (!prepass()) return err_;
    if (cs_) p_.shared_bytes = m_.shared_bytes;
    entry();
    for (size_t i = 0; i < m_.code.size() && !err_; ++i) {
        const Inst& in = m_.code[i];
        const OpClass cls = op_info(in.op).cls;
        if (cls == OpClass::kCtl) flow(in, i);
        else if (cls == OpClass::kTex) tex(in);
        else if (cls == OpClass::kMem) mem(in);
        else alu(in);
    }
    exit_seq();
    sph_.kills = p_.kills;
    sph_.broadcast = o_.color0_broadcast;
    p_.early_depth = fp_ && m_.early_depth; // NVK: SET_API_MANDATED_EARLY_Z = early_fragment_tests
    if (!err_ && (L_.failed() || cf_.failed())) err_ = "out of memory";
    return err_;
}

} // namespace

const char* select(const Module& m, const Sm20Options& o, Lir& L, Sm20Program& p, SphDesc& sph) {
    Isel s(m, o, L, p, sph);
    return s.run();
}

} // namespace fb::nvf::cg
