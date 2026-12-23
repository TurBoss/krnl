// Broadcom V3D 4.2 / 7.1 QPU instruction encoder, decoder and disassembler
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "qpu.h"

namespace fb::v3d::qpu {

namespace {

// ALU word: mul op 63:58, signal 57:53, condition 52:46, mm 45, ma 44, mul waddr 43:38,
// add waddr 37:32, add op 31:24, then 4.2 muxes or 7.1 raddr_c/d, raddr_a 11:6, raddr_b 5:0
constexpr unsigned kMulOpLo = 58, kSigLo = 53, kCondLo = 46, kMM = 45, kMA = 44, kWaddrMLo = 38,
    kWaddrALo = 32, kAddOpLo = 24, kMulBLo = 21, kMulALo = 18, kAddBLo = 15, kAddALo = 12,
    kRaddrCLo = 18, kRaddrDLo = 12, kRaddrALo = 6, kRaddrBLo = 0;
// Branch word: offset[23:3] 55:35, cond 34:32, offset[31:24] 31:24, msfign 22:21, bdu 17:15,
// ub 14, bdi 13:12, raddr_a 11:6; bits 57:56 = 2 and mul op 0 mark it
constexpr unsigned kBrAddrLo = 35, kBrCondLo = 32, kBrAddrHiLo = 24, kBrMsfignLo = 21,
    kBrBduLo = 15, kBrUb = 14, kBrBdiLo = 12;

constexpr uint32_t get(uint64_t w, unsigned lo, unsigned n) { return uint32_t(w >> lo) & ((1u << n) - 1); }
constexpr uint64_t put(uint32_t v, unsigned lo) { return uint64_t(v) << lo; }

bool fail(const char** err, const char* why) {
    if (err) *err = why;
    return false;
}

// Signal field (Mesa qpu_pack.c v3d42_sig_map/v3d71_sig_map); codes 0-11 combine
// thrsw (bit 0), ldunif (bit 1) and nothing/ldtmu/ldvary (bits 3:2)
bool sig_decode(bool v71, uint32_t code, uint32_t& s) {
    using namespace sig;
    const uint32_t t = code & 1 ? kThrsw : 0;
    if (code < 12) {
        const uint32_t ld = code >> 2 == 1 ? kLdtmu : code >> 2 == 2 ? kLdvary : 0;
        s = t | (code & 2 ? kLdunif : 0) | ld;
        return true;
    }
    switch (code) {
    case 12: case 13: s = t | kLdunifrf; return true;
    case 14: s = v71 ? kSmimmA : kSmimmB | kLdvary; return true;
    case 15: s = kSmimmB; return true;
    case 16: s = kLdtlb; return true;
    case 17: s = kLdtlbu; return true;
    case 18: case 19: case 20: case 21: s = kWrtmuc | t | ((code - 18) & 2 ? kLdvary : 0); return true;
    case 22: s = kUcb; return true;
    case 23: s = kRotate; return !v71;
    case 24: s = kLdunifa; return true;
    case 25: s = kLdunifarf; return true;
    case 26: case 27: s = t | kLdtmu | kWrtmuc; return v71;
    case 30: s = kSmimmC; return v71;
    case 31: s = v71 ? kSmimmD : kSmimmB | kLdtmu; return true;
    default: return false;
    }
}

bool sig_encode(bool v71, uint32_t s, uint32_t& code) {
    for (uint32_t c = 0; c < 32; ++c) {
        uint32_t d;
        if (sig_decode(v71, c, d) && d == s) {
            code = c;
            return true;
        }
    }
    return false;
}

// Condition field (Mesa qpu_pack.c v3d_qpu_flags_pack): one push or update alone, ac with mpf,
// mc with apf, mc with ac or auf
bool flags_decode(uint32_t f, Instr& in) {
    auto& a = in.add;
    auto& m = in.mul;
    if (f == 0) return true;
    if (f < 4) a.pf = PushFlag(f);
    else if (f < 16) a.uf = UpdateFlag(f);
    else if (f == 16) return false;
    else if (f < 20) m.pf = PushFlag(f & 3);
    else if (f < 32) m.uf = UpdateFlag(f & 15);
    else if (f < 48) a.cond = Cond(((f >> 2) & 3) + 1), m.pf = PushFlag(f & 3);
    else if (f < 64) m.cond = Cond(((f >> 2) & 3) + 1), a.pf = PushFlag(f & 3);
    else {
        m.cond = Cond(((f >> 4) & 3) + 1);
        if ((f >> 2) & 3) a.uf = UpdateFlag(f & 15);
        else a.cond = Cond((f & 3) + 1);
    }
    return true;
}

bool flags_encode(const Instr& in, uint32_t& f) {
    const auto& a = in.add;
    const auto& m = in.mul;
    const uint32_t ac = uint32_t(a.cond), mc = uint32_t(m.cond), apf = uint32_t(a.pf),
        mpf = uint32_t(m.pf), auf = uint32_t(a.uf), muf = uint32_t(m.uf);
    if (ac > 4 || mc > 4 || apf > 3 || mpf > 3 || auf > 15 || muf > 15 ||
        (auf && auf < 4) || (muf && muf < 4))
        return false;
    if (!ac && !mc) {
        if ((apf != 0) + (auf != 0) + (mpf != 0) + (muf != 0) > 1) return false;
        f = apf ? apf : auf ? auf : mpf ? 0x10 | mpf : muf ? 0x10 | muf : 0;
        return true;
    }
    if (ac && !mc) {
        if (apf || auf || muf) return false;
        f = 0x20 | (ac - 1) << 2 | mpf;
        return true;
    }
    if (mpf || muf || (ac && (apf || auf)) || (apf && auf)) return false;
    if (ac) f = 0x40 | (mc - 1) << 4 | (ac - 1);
    else if (auf) f = 0x40 | (mc - 1) << 4 | auf;
    else f = 0x30 | (mc - 1) << 2 | apf;
    return true;
}

// f32 input unpack code: 0 abs, 1 none, 2 l, 3 h; 7.1 fmov adds 4 sat, 5 nsat, 6 max0
constexpr Unpack kF32Unpack[7] = {Unpack::kAbs, Unpack::kNone, Unpack::kL, Unpack::kH,
                                  Unpack::kSat, Unpack::kNsat, Unpack::kMax0};
// 2x16 input unpack code 0..4, 7.1 integer mov unpack code 0..4
constexpr Unpack kF16Unpack[5] = {Unpack::kNone, Unpack::kFF, Unpack::kLL, Unpack::kHH, Unpack::kSwap};
constexpr Unpack kIntUnpack[5] = {Unpack::kNone, Unpack::kUL, Unpack::kUH, Unpack::kIL, Unpack::kIH};

template <size_t N> int code_of(const Unpack (&t)[N], Unpack u, size_t n = N) {
    for (size_t i = 0; i < n; ++i)
        if (t[i] == u) return int(i);
    return -1;
}

template <size_t N> bool unpack_of(const Unpack (&t)[N], uint32_t c, Unpack& u, size_t n = N) {
    if (c >= n) return false;
    u = t[c];
    return true;
}

// Add ops told apart by a selector: 4.2 mux_b << 3 | mux_a (mux_a stays the source of the
// one-source ops), 7.1 raddr_b (Mesa qpu_pack.c v3d42_add_ops/v3d71_add_ops)
struct SelOp {
    AddOp op;
    uint8_t opcode, lo, hi;
};

constexpr SelOp kSel42[] = {
    {AddOp::kNot, 186, 0, 7}, {AddOp::kNeg, 186, 8, 15}, {AddOp::kFlapush, 186, 16, 23},
    {AddOp::kFlbpush, 186, 24, 31}, {AddOp::kFlpop, 186, 32, 39}, {AddOp::kRecip, 186, 40, 47},
    {AddOp::kSetmsf, 186, 48, 55}, {AddOp::kSetrevf, 186, 56, 63},
    {AddOp::kNop, 187, 0, 0}, {AddOp::kTidx, 187, 1, 1}, {AddOp::kEidx, 187, 2, 2},
    {AddOp::kLr, 187, 3, 3}, {AddOp::kVfla, 187, 4, 4}, {AddOp::kVflna, 187, 5, 5},
    {AddOp::kVflb, 187, 6, 6}, {AddOp::kVflnb, 187, 7, 7}, {AddOp::kFxcd, 187, 8, 10},
    {AddOp::kXcd, 187, 11, 11}, {AddOp::kFycd, 187, 12, 14}, {AddOp::kYcd, 187, 15, 15},
    {AddOp::kMsf, 187, 16, 16}, {AddOp::kRevf, 187, 17, 17}, {AddOp::kIid, 187, 18, 18},
    {AddOp::kSampid, 187, 19, 19}, {AddOp::kBarrierid, 187, 20, 20}, {AddOp::kTmuwt, 187, 21, 21},
    {AddOp::kVpmwt, 187, 22, 22}, {AddOp::kFlafirst, 187, 23, 23}, {AddOp::kFlnafirst, 187, 24, 24},
    {AddOp::kVpmsetup, 187, 25, 31},
    {AddOp::kLdvpmvIn, 188, 0, 7}, {AddOp::kLdvpmdIn, 188, 8, 15}, {AddOp::kLdvpmp, 188, 16, 23},
    {AddOp::kRsqrt, 188, 24, 31}, {AddOp::kExp, 188, 32, 39}, {AddOp::kLog, 188, 40, 47},
    {AddOp::kSin, 188, 48, 55}, {AddOp::kRsqrt2, 188, 56, 63},
    {AddOp::kClz, 252, 24, 31},
};

constexpr SelOp kSel71[] = {
    {AddOp::kNot, 186, 0, 0}, {AddOp::kNeg, 186, 1, 1}, {AddOp::kFlapush, 186, 2, 2},
    {AddOp::kFlbpush, 186, 3, 3}, {AddOp::kFlpop, 186, 4, 4}, {AddOp::kClz, 186, 5, 5},
    {AddOp::kSetmsf, 186, 6, 6}, {AddOp::kSetrevf, 186, 7, 7},
    {AddOp::kNop, 187, 0, 0}, {AddOp::kTidx, 187, 1, 1}, {AddOp::kEidx, 187, 2, 2},
    {AddOp::kLr, 187, 3, 3}, {AddOp::kVfla, 187, 4, 4}, {AddOp::kVflna, 187, 5, 5},
    {AddOp::kVflb, 187, 6, 6}, {AddOp::kVflnb, 187, 7, 7}, {AddOp::kXcd, 187, 8, 8},
    {AddOp::kYcd, 187, 9, 9}, {AddOp::kMsf, 187, 10, 10}, {AddOp::kRevf, 187, 11, 11},
    {AddOp::kIid, 187, 12, 12}, {AddOp::kSampid, 187, 13, 13}, {AddOp::kBarrierid, 187, 14, 14},
    {AddOp::kTmuwt, 187, 15, 15}, {AddOp::kVpmwt, 187, 16, 16}, {AddOp::kFlafirst, 187, 17, 17},
    {AddOp::kFlnafirst, 187, 18, 18}, {AddOp::kFxcd, 187, 32, 34}, {AddOp::kFycd, 187, 36, 38},
    {AddOp::kSetnnmodeUU, 187, 48, 48}, {AddOp::kSetnnmodeSU, 187, 49, 49},
    {AddOp::kSetnnmodeUS, 187, 50, 50}, {AddOp::kSetnnmodeSS, 187, 51, 51},
    {AddOp::kLdvpmvIn, 188, 0, 0}, {AddOp::kLdvpmdIn, 188, 1, 1}, {AddOp::kLdvpmp, 188, 2, 2},
    {AddOp::kRecip, 188, 32, 32}, {AddOp::kRsqrt, 188, 33, 33}, {AddOp::kExp, 188, 34, 34},
    {AddOp::kLog, 188, 35, 35}, {AddOp::kSin, 188, 36, 36}, {AddOp::kRsqrt2, 188, 37, 37},
    {AddOp::kBallot, 188, 38, 38}, {AddOp::kBcastf, 188, 39, 39}, {AddOp::kAlleq, 188, 40, 40},
    {AddOp::kAllfeq, 188, 41, 41},
    // 191: sign override/flip of each f16 half; Mesa exposes only the four uniform variants
    {AddOp::kVfmov, 191, 0, 0}, {AddOp::kVfabs, 191, 5, 5}, {AddOp::kVfneg, 191, 10, 10},
    {AddOp::kVfnab, 191, 15, 15},
};

template <size_t N> const SelOp* sel_by_code(const SelOp (&t)[N], uint32_t opcode, uint32_t s) {
    for (const auto& e : t)
        if (e.opcode == opcode && s >= e.lo && s <= e.hi) return &e;
    return nullptr;
}

template <size_t N> const SelOp* sel_by_op(const SelOp (&t)[N], AddOp op) {
    for (const auto& e : t)
        if (e.op == op) return &e;
    return nullptr;
}

const SelOp* sel_find(bool v71, uint32_t opcode, uint32_t s) {
    return v71 ? sel_by_code(kSel71, opcode, s) : sel_by_code(kSel42, opcode, s);
}

// fround group by index: 4.2 op 245 + r / 2 (+4 l, +8 h input), mux_b (r & 1) << 2 | low;
// 7.1 op 245 (r < 4) or 246, raddr_b (r & 3) << 4 | unpack << 2 | low; low 3 = to-int variant
constexpr AddOp kRound[6] = {AddOp::kFround, AddOp::kFtrunc, AddOp::kFfloor, AddOp::kFceil,
                             AddOp::kFdx, AddOp::kFdy};
constexpr AddOp kToInt[4] = {AddOp::kFtoin, AddOp::kFtoiz, AddOp::kFtouz, AddOp::kFtoc};

int round_index(AddOp op, bool& to_int) {
    for (int i = 0; i < 6; ++i)
        if (kRound[i] == op) return to_int = false, i;
    for (int i = 0; i < 4; ++i)
        if (kToInt[i] == op) return to_int = true, i;
    return -1;
}

bool round_decode(uint32_t r, uint32_t ucode, uint32_t low, Alu<AddOp>& a) {
    if (low == 3) {
        if (r >= 4) return false;
        a.op = kToInt[r];
    } else {
        a.op = kRound[r];
        a.pack = Pack(low);
    }
    return unpack_of(kF32Unpack, ucode, a.a.unpack, 4);
}

// 7.1 fmov/mov selector (add op 249, mul op 14): fmov pack | f32 unpack << 2, mov 3 | unpack << 2
template <class Op> bool fmov71_decode(uint32_t s, Op fmov, Op mov, Alu<Op>& x) {
    if (s >= 32) return false;
    if ((s & 3) == 3) {
        x.op = mov;
        return unpack_of(kIntUnpack, s >> 2, x.a.unpack);
    }
    x.op = fmov;
    x.pack = Pack(s & 3);
    return unpack_of(kF32Unpack, s >> 2, x.a.unpack);
}

template <class Op> bool fmov71_encode(const Alu<Op>& x, bool mov, uint32_t& s) {
    if (x.b.unpack != Unpack::kNone) return false;
    if (mov) {
        const int c = code_of(kIntUnpack, x.a.unpack);
        if (c < 0 || x.pack != Pack::kNone) return false;
        s = 3 | uint32_t(c) << 2;
        return true;
    }
    const int c = code_of(kF32Unpack, x.a.unpack);
    if (c < 0 || x.pack > Pack::kH) return false;
    s = uint32_t(x.pack) | uint32_t(c) << 2;
    return true;
}

// Commutative pairs fadd/faddnf and fmin/fmax are told apart by the order of their operands
// (Mesa qpu_pack.c v3d71_qpu_add_unpack)
uint32_t order_key(bool v71, bool smimm, uint32_t ucode, uint32_t field) {
    return v71 ? (smimm ? 256 : 0) + ucode * 64 + field : ucode * 8 + field;
}

bool add_decode(bool v71, uint64_t w, Instr& in) {
    auto& a = in.add;
    const uint32_t op = get(w, kAddOpLo, 8), ucode_a = (op >> 2) & 3, ucode_b = op & 3;
    uint32_t fa, fb, s;
    a.waddr = uint8_t(get(w, kWaddrALo, 6));
    a.magic = get(w, kMA, 1);
    if (v71) {
        fa = a.a.raddr = uint8_t(get(w, kRaddrALo, 6));
        fb = a.b.raddr = uint8_t(get(w, kRaddrBLo, 6));
        s = fb;
    } else {
        fa = get(w, kAddALo, 3), fb = get(w, kAddBLo, 3);
        a.a.mux = Mux(fa), a.b.mux = Mux(fb);
        s = fb << 3 | fa;
    }
    auto f2 = [&](AddOp base) {
        a.op = base;
        a.pack = Pack((op >> 4) & 3);
        unpack_of(kF32Unpack, ucode_a, a.a.unpack);
        unpack_of(kF32Unpack, ucode_b, a.b.unpack);
        const bool smimm_a = in.sig & sig::kSmimmA, smimm_b = in.sig & sig::kSmimmB;
        if (order_key(v71, smimm_a, ucode_a, fa) > order_key(v71, smimm_b, ucode_b, fb)) {
            if (base == AddOp::kFadd) a.op = AddOp::kFaddnf;
            if (base == AddOp::kFmin) a.op = AddOp::kFmax;
        }
        return true;
    };
    auto f16 = [&](AddOp o, uint32_t c) {
        a.op = o;
        return unpack_of(kF16Unpack, c, a.a.unpack);
    };
    auto ldvpm = [&](AddOp in_op, AddOp out_op) {
        a.op = a.magic ? out_op : in_op;
        a.magic = false;
        return true;
    };
    auto stvpm = [&]() {
        if (a.magic || a.waddr > 2) return false;
        a.op = a.waddr == 0 ? AddOp::kStvpmv : a.waddr == 1 ? AddOp::kStvpmd : AddOp::kStvpmp;
        return true;
    };
    auto plain = [&](AddOp o) {
        a.op = o;
        return true;
    };

    if (op < 48) return f2(AddOp::kFadd);
    if (op < 64) {
        if (op <= 52) return v71 && f16(AddOp::kVfadd, op - 48);
        if (ucode_b == 0) return plain(ucode_a == 2 ? AddOp::kAdd : AddOp::kSub);
        a.op = AddOp::kVfpack;
        unpack_of(kF32Unpack, ucode_a, a.a.unpack);
        unpack_of(kF32Unpack, ucode_b, a.b.unpack);
        return true;
    }
    if (op < 112) return f2(AddOp::kFsub);
    if (op < 120) return v71 && f16(AddOp::kVfsub, op & 7);
    if (op < 128) return plain(AddOp(uint32_t(AddOp::kMin) + op - 120));
    if (op < 176) return f2(AddOp::kFmin);
    if (op < 181) return f16(AddOp::kVfmin, op & 7);
    if (op < 186) return plain(AddOp(uint32_t(AddOp::kAnd) + op - 181));
    if (op >= 192 && op < (v71 ? 208u : 240u)) return f2(AddOp::kFcmp);
    if (op >= 240 && op < 245) return f16(AddOp::kVfmax, op & 7);

    if (v71) {
        switch (op) {
        case 189: return ldvpm(AddOp::kLdvpmgIn, AddOp::kLdvpmgOut);
        case 190: return stvpm();
        case 245: return round_decode(s >> 4, (s >> 2) & 3, s & 3, a);
        case 246:
            if (s < 32) return round_decode(4 + (s >> 4), (s >> 2) & 3, s & 3, a);
            if (s >= 40 || (s & 3) == 3) return false;
            a.op = s & 4 ? AddOp::kUtof : AddOp::kItof;
            a.pack = Pack(s & 3);
            return true;
        case 247: return plain(AddOp::kVpack);
        case 248: return plain(AddOp::kV8pack);
        case 249: return fmov71_decode(s, AddOp::kFmov, AddOp::kMov, a);
        case 250: return plain(AddOp::kV10pack);
        case 251: return plain(AddOp::kV11fpack);
        case 252: return plain(AddOp::kRotq);
        case 253: return plain(AddOp::kRot);
        case 254: return plain(AddOp::kShuffle);
        default:
            if (op >= 208 && op < 216) return f16(AddOp::kVfcmp, op & 7);
            break;
        }
    } else {
        switch (op) {
        case 189: return ldvpm(AddOp::kLdvpmgIn, AddOp::kLdvpmgOut);
        case 248: return stvpm();
        case 252:
            if ((fb & 3) == 3) break;
            a.op = fb & 4 ? AddOp::kUtof : AddOp::kItof;
            a.pack = Pack(fb & 3);
            return true;
        default:
            // 245-247 with f32 input, 249-251 with .l, 253-255 with .h
            if (op >= 245 && (op & 3) != 0) {
                const uint32_t k = (op & 3) - 1, ucode = ((op - 245) >> 2) + 1;
                return round_decode(k * 2 + (fb >> 2), ucode, fb & 3, a);
            }
            break;
        }
    }

    const SelOp* e = sel_find(v71, op, s);
    if (!e) return false;
    a.op = e->op;
    if (a.op == AddOp::kLdvpmvIn) return ldvpm(AddOp::kLdvpmvIn, AddOp::kLdvpmvOut);
    if (a.op == AddOp::kLdvpmdIn) return ldvpm(AddOp::kLdvpmdIn, AddOp::kLdvpmdOut);
    // ldvpmp keeps MA clear like the other loads (Mesa's packer asserts it)
    if (a.op == AddOp::kLdvpmp) return !a.magic;
    return true;
}

bool mul_decode(bool v71, uint64_t w, Instr& in) {
    auto& m = in.mul;
    const uint32_t op = get(w, kMulOpLo, 6);
    uint32_t fa, fb;
    m.waddr = uint8_t(get(w, kWaddrMLo, 6));
    m.magic = get(w, kMM, 1);
    if (v71) {
        fa = m.a.raddr = uint8_t(get(w, kRaddrCLo, 6));
        fb = m.b.raddr = uint8_t(get(w, kRaddrDLo, 6));
    } else {
        fa = get(w, kMulALo, 3), fb = get(w, kMulBLo, 3);
        m.a.mux = Mux(fa), m.b.mux = Mux(fb);
    }
    switch (op) {
    case 1: m.op = MulOp::kAdd; return true;
    case 2: m.op = MulOp::kSub; return true;
    case 3: m.op = MulOp::kUmul24; return true;
    case 4: case 5: case 6: case 7: case 8:
        m.op = MulOp::kVfmul;
        return unpack_of(kF16Unpack, op - 4, m.a.unpack);
    case 9: m.op = MulOp::kSmul24; return true;
    case 10: m.op = MulOp::kMultop; return true;
    case 11: m.op = MulOp::kV8dot; return v71;
    case 14:
        if (v71) {
            if (fb < 32) return fmov71_decode(fb, MulOp::kFmov, MulOp::kMov, m);
            if (fb < 40) m.op = MulOp(uint32_t(MulOp::kFtounorm16) + fb - 32);
            else if (fb == 48 || fb == 49) m.op = MulOp(uint32_t(MulOp::kVftounorm10lo) + fb - 48);
            else if (fb == 63) m.op = MulOp::kNop;
            else return false;
            return true;
        }
        m.op = MulOp::kFmov;
        m.pack = Pack(fb >> 2);
        return unpack_of(kF32Unpack, fb & 3, m.a.unpack);
    case 15:
        if (v71) return false;
        if (fb < 4) {
            m.op = MulOp::kFmov;
            m.pack = Pack::kH;
            return unpack_of(kF32Unpack, fb, m.a.unpack);
        }
        if (fb == 4 && fa == 0) m.op = MulOp::kNop;
        else if (fb == 7) m.op = MulOp::kMov;
        else return false;
        return true;
    default:
        if (op < 16) return false;
        m.op = MulOp::kFmul;
        m.pack = Pack((op >> 4) - 1);
        unpack_of(kF32Unpack, (op >> 2) & 3, m.a.unpack);
        unpack_of(kF32Unpack, op & 3, m.b.unpack);
        return true;
    }
}

constexpr uint8_t kPackOps71[4] = {247, 248, 250, 251};  // vpack, v8pack, v10pack, v11fpack

bool no_mods(const Input& a, const Input& b, Pack p) {
    return a.unpack == Unpack::kNone && b.unpack == Unpack::kNone && p == Pack::kNone;
}

bool add_encode(bool v71, const Instr& in, uint32_t& sigs, uint64_t& w, const char** err) {
    const auto& a = in.add;
    const int n = num_src(a.op);
    uint32_t fa = v71 ? a.a.raddr : uint32_t(a.a.mux), fb = v71 ? a.b.raddr : uint32_t(a.b.mux);
    uint32_t opc = 0, waddr = a.waddr, ma = a.magic;
    if (fa > (v71 ? 63u : 7u) || fb > (v71 ? 63u : 7u)) return fail(err, "add operand field out of range");
    const char* bad_mod = "add pack/unpack not encodable for this op";
    const int ua = code_of(kF32Unpack, a.a.unpack, 4), ub = code_of(kF32Unpack, a.b.unpack, 4);

    switch (a.op) {
    case AddOp::kFadd: case AddOp::kFaddnf: case AddOp::kFsub: case AddOp::kFmin:
    case AddOp::kFmax: case AddOp::kFcmp: {
        const bool no_pack = v71 && a.op == AddOp::kFcmp;
        if (ua < 0 || ub < 0 || a.pack > Pack::kH || (no_pack && a.pack != Pack::kNone))
            return fail(err, bad_mod);
        uint32_t ca = uint32_t(ua), cb = uint32_t(ub);
        opc = a.op == AddOp::kFsub ? 64 : a.op == AddOp::kFmin || a.op == AddOp::kFmax ? 128
            : a.op == AddOp::kFcmp ? 192 : 0;
        if (a.op != AddOp::kFsub && a.op != AddOp::kFcmp) {
            const bool want_gt = a.op == AddOp::kFaddnf || a.op == AddOp::kFmax;
            const uint32_t ka = order_key(v71, sigs & sig::kSmimmA, ca, fa),
                kb = order_key(v71, sigs & sig::kSmimmB, cb, fb);
            if (ka == kb && want_gt) return fail(err, "faddnf/fmax need two distinct operands");
            if ((ka > kb) != want_gt) {
                uint32_t t = ca; ca = cb; cb = t;
                t = fa; fa = fb; fb = t;
                // 7.1 immediates belong to the operand, 4.2 ones to the raddr_b port
                const uint32_t sa = sigs & sig::kSmimmA, sb = sigs & sig::kSmimmB;
                if (v71) sigs = (sigs & ~(sig::kSmimmA | sig::kSmimmB)) | (sa ? sig::kSmimmB : 0) | (sb ? sig::kSmimmA : 0);
            }
        }
        opc |= uint32_t(a.pack) << 4 | ca << 2 | cb;
        break;
    }
    case AddOp::kVfpack:
        if (ua < 1 || ub < 1 || a.pack != Pack::kNone) return fail(err, bad_mod);
        opc = 0x30 | uint32_t(ua) << 2 | uint32_t(ub);
        break;
    case AddOp::kVfmin: case AddOp::kVfmax: case AddOp::kVfadd: case AddOp::kVfsub: case AddOp::kVfcmp: {
        if (!v71 && a.op != AddOp::kVfmin && a.op != AddOp::kVfmax) return fail(err, "op needs V3D 7.1");
        const int c = code_of(kF16Unpack, a.a.unpack);
        if (c < 0 || a.b.unpack != Unpack::kNone || a.pack != Pack::kNone) return fail(err, bad_mod);
        opc = a.op == AddOp::kVfmin ? 176 : a.op == AddOp::kVfmax ? 240 : a.op == AddOp::kVfadd ? 48
            : a.op == AddOp::kVfsub ? 112 : 208;
        opc += uint32_t(c);
        break;
    }
    case AddOp::kFround: case AddOp::kFtrunc: case AddOp::kFfloor: case AddOp::kFceil:
    case AddOp::kFdx: case AddOp::kFdy: case AddOp::kFtoin: case AddOp::kFtoiz:
    case AddOp::kFtouz: case AddOp::kFtoc: {
        bool to_int = false;
        const uint32_t r = uint32_t(round_index(a.op, to_int));
        // 4.2 has no .abs here: op 241-243 belong to vfmax
        if (ua < (v71 ? 0 : 1) || a.b.unpack != Unpack::kNone || a.pack > Pack::kH ||
            (to_int && a.pack != Pack::kNone))
            return fail(err, bad_mod);
        const uint32_t low = to_int ? 3 : uint32_t(a.pack);
        if (v71) {
            opc = r < 4 ? 245 : 246;
            fb = (r & 3) << 4 | uint32_t(ua) << 2 | low;
        } else {
            opc = 245 + r / 2 + 4 * (uint32_t(ua) - 1);
            fb = (r & 1) << 2 | low;
        }
        break;
    }
    case AddOp::kItof: case AddOp::kUtof: {
        const uint32_t u = a.op == AddOp::kUtof ? 4 : 0;
        if (a.a.unpack != Unpack::kNone || a.b.unpack != Unpack::kNone || a.pack > Pack::kH)
            return fail(err, bad_mod);
        opc = v71 ? 246 : 252;
        fb = (v71 ? 32 : 0) | u | uint32_t(a.pack);
        break;
    }
    case AddOp::kFmov: case AddOp::kMov:
        if (!v71) return fail(err, "op needs V3D 7.1");
        if (!fmov71_encode(a, a.op == AddOp::kMov, fb)) return fail(err, bad_mod);
        opc = 249;
        break;
    case AddOp::kStvpmv: case AddOp::kStvpmd: case AddOp::kStvpmp:
        if (!no_mods(a.a, a.b, a.pack)) return fail(err, bad_mod);
        opc = v71 ? 190 : 248;
        waddr = uint32_t(a.op) - uint32_t(AddOp::kStvpmv), ma = 0;
        break;
    default: {
        if (!no_mods(a.a, a.b, a.pack)) return fail(err, bad_mod);
        const bool ld = a.op == AddOp::kLdvpmvIn || a.op == AddOp::kLdvpmvOut ||
            a.op == AddOp::kLdvpmdIn || a.op == AddOp::kLdvpmdOut ||
            a.op == AddOp::kLdvpmgIn || a.op == AddOp::kLdvpmgOut || a.op == AddOp::kLdvpmp;
        if (ld) {
            if (a.magic) return fail(err, "ldvpm destination must be a register");
            ma = a.op == AddOp::kLdvpmvOut || a.op == AddOp::kLdvpmdOut || a.op == AddOp::kLdvpmgOut;
        }
        const uint32_t i = uint32_t(a.op);
        if (a.op == AddOp::kAdd) opc = 56;
        else if (a.op == AddOp::kSub) opc = 60;
        else if (i >= uint32_t(AddOp::kMin) && i <= uint32_t(AddOp::kRor)) opc = 120 + i - uint32_t(AddOp::kMin);
        else if (i >= uint32_t(AddOp::kAnd) && i <= uint32_t(AddOp::kVsub)) opc = 181 + i - uint32_t(AddOp::kAnd);
        else if (a.op == AddOp::kLdvpmgIn || a.op == AddOp::kLdvpmgOut) opc = 189;
        else if (v71 && i >= uint32_t(AddOp::kVpack) && i <= uint32_t(AddOp::kV11fpack))
            opc = kPackOps71[i - uint32_t(AddOp::kVpack)];
        else if (v71 && i >= uint32_t(AddOp::kRotq) && i <= uint32_t(AddOp::kShuffle))
            opc = 252 + i - uint32_t(AddOp::kRotq);
        else {
            const AddOp base = a.op == AddOp::kLdvpmvOut ? AddOp::kLdvpmvIn
                : a.op == AddOp::kLdvpmdOut ? AddOp::kLdvpmdIn : a.op;
            const SelOp* e = v71 ? sel_by_op(kSel71, base) : sel_by_op(kSel42, base);
            if (!e) return fail(err, "add op not available on this version");
            opc = e->opcode;
            const uint32_t raw = v71 ? fb : fb << 3 | fa;
            uint32_t s = raw >= e->lo && raw <= e->hi ? raw : e->lo;
            if (!v71 && n == 1) {
                s = (e->lo & ~7u) | fa;
                if (s < e->lo || s > e->hi) return fail(err, "add source mux not encodable for this op");
            }
            if (v71) fb = s;
            else fa = s & 7, fb = s >> 3;
        }
        break;
    }
    }
    w |= put(opc, kAddOpLo) | put(waddr, kWaddrALo) | put(ma, kMA);
    if (v71) w |= put(fa, kRaddrALo) | put(fb, kRaddrBLo);
    else w |= put(fa, kAddALo) | put(fb, kAddBLo);
    return true;
}

bool mul_encode(bool v71, const Instr& in, uint64_t& w, const char** err) {
    const auto& m = in.mul;
    uint32_t fa = v71 ? m.a.raddr : uint32_t(m.a.mux), fb = v71 ? m.b.raddr : uint32_t(m.b.mux), opc = 0;
    if (fa > (v71 ? 63u : 7u) || fb > (v71 ? 63u : 7u)) return fail(err, "mul operand field out of range");
    const char* bad_mod = "mul pack/unpack not encodable for this op";
    const uint32_t i = uint32_t(m.op);
    switch (m.op) {
    case MulOp::kAdd: case MulOp::kSub: case MulOp::kUmul24: case MulOp::kSmul24:
    case MulOp::kMultop: case MulOp::kV8dot:
        if (!no_mods(m.a, m.b, m.pack)) return fail(err, bad_mod);
        if (m.op == MulOp::kV8dot && !v71) return fail(err, "op needs V3D 7.1");
        opc = m.op == MulOp::kAdd ? 1 : m.op == MulOp::kSub ? 2 : m.op == MulOp::kUmul24 ? 3
            : m.op == MulOp::kSmul24 ? 9 : m.op == MulOp::kMultop ? 10 : 11;
        break;
    case MulOp::kVfmul: {
        const int c = code_of(kF16Unpack, m.a.unpack);
        if (c < 0 || m.b.unpack != Unpack::kNone || m.pack != Pack::kNone) return fail(err, bad_mod);
        opc = 4 + uint32_t(c);
        break;
    }
    case MulOp::kFmul: {
        const int ua = code_of(kF32Unpack, m.a.unpack, 4), ub = code_of(kF32Unpack, m.b.unpack, 4);
        if (ua < 0 || ub < 0 || m.pack > Pack::kH) return fail(err, bad_mod);
        opc = 16 + (uint32_t(m.pack) << 4) + (uint32_t(ua) << 2) + uint32_t(ub);
        break;
    }
    case MulOp::kFmov: case MulOp::kMov:
        if (v71) {
            if (!fmov71_encode(m, m.op == MulOp::kMov, fb)) return fail(err, bad_mod);
            opc = 14;
        } else if (m.op == MulOp::kMov) {
            if (!no_mods(m.a, m.b, m.pack)) return fail(err, bad_mod);
            opc = 15, fb = 7;
        } else {
            const int ua = code_of(kF32Unpack, m.a.unpack, 4);
            if (ua < 0 || m.b.unpack != Unpack::kNone || m.pack > Pack::kH) return fail(err, bad_mod);
            opc = 14 | uint32_t(m.pack) >> 1;
            fb = (uint32_t(m.pack) & 1) << 2 | uint32_t(ua);
        }
        break;
    case MulOp::kNop:
        if (!no_mods(m.a, m.b, m.pack)) return fail(err, bad_mod);
        opc = v71 ? 14 : 15;
        if (v71) fb = 63;
        else fa = 0, fb = 4;
        break;
    default:
        if (!v71) return fail(err, "op needs V3D 7.1");
        if (!no_mods(m.a, m.b, m.pack)) return fail(err, bad_mod);
        opc = 14;
        fb = i >= uint32_t(MulOp::kVftounorm10lo) ? 48 + i - uint32_t(MulOp::kVftounorm10lo)
            : 32 + i - uint32_t(MulOp::kFtounorm16);
        break;
    }
    w |= put(opc, kMulOpLo) | put(m.waddr, kWaddrMLo) | put(m.magic, kMM);
    if (v71) w |= put(fa, kRaddrCLo) | put(fb, kRaddrDLo);
    else w |= put(fa, kMulALo) | put(fb, kMulBLo);
    return true;
}

bool branch_encode(const Branch& b, uint64_t& w, const char** err) {
    if (b.cond > BranchCond::kAllNa || b.msfign > Msfign::kQ || b.bdi > BranchDest::kRegfile ||
        b.bdu > BranchDest::kRegfile || b.raddr_a > 63)
        return fail(err, "branch field out of range");
    if (b.offset & 7) return fail(err, "branch offset must be a multiple of 8");
    const uint32_t off = uint32_t(b.offset);
    const uint32_t cond = b.cond == BranchCond::kAlways ? 0 : uint32_t(b.cond) + 1;
    w = put(2, 56) | put((off >> 3) & 0x1fffff, kBrAddrLo) | put(cond, kBrCondLo) |
        put(off >> 24, kBrAddrHiLo) | put(uint32_t(b.msfign), kBrMsfignLo) |
        put(uint32_t(b.bdi), kBrBdiLo) | put(b.raddr_a, kRaddrALo);
    if (b.ub) w |= put(1, kBrUb) | put(uint32_t(b.bdu), kBrBduLo);
    return true;
}

bool branch_decode(uint64_t w, Branch& b) {
    const uint32_t cond = get(w, kBrCondLo, 3), msfign = get(w, kBrMsfignLo, 2);
    if (cond == 1 || msfign == 3) return false;
    b.cond = cond ? BranchCond(cond - 1) : BranchCond::kAlways;
    b.msfign = Msfign(msfign);
    b.bdi = BranchDest(get(w, kBrBdiLo, 2));
    b.ub = get(w, kBrUb, 1);
    if (b.ub) {
        const uint32_t bdu = get(w, kBrBduLo, 3);
        if (bdu > 3) return false;
        b.bdu = BranchDest(bdu);
    }
    b.raddr_a = uint8_t(get(w, kRaddrALo, 6));
    b.offset = int32_t(get(w, kBrAddrLo, 21) << 3 | get(w, kBrAddrHiLo, 8) << 24);
    return true;
}

template <class I> auto& input(I& in, Operand o) {
    switch (o) {
    case Operand::kAddA: return in.add.a;
    case Operand::kAddB: return in.add.b;
    case Operand::kMulA: return in.mul.a;
    default: return in.mul.b;
    }
}

bool reads(const Instr& in, Operand o) {
    switch (o) {
    case Operand::kAddA: return num_src(in.add.op) >= 1;
    case Operand::kAddB: return num_src(in.add.op) >= 2;
    case Operand::kMulA: return num_src(in.mul.op) >= 1;
    default: return num_src(in.mul.op) >= 2;
    }
}

constexpr uint32_t kSmimmOf[4] = {sig::kSmimmA, sig::kSmimmB, sig::kSmimmC, sig::kSmimmD};

// Whether a 4.2 operand other than skip reads through mux m
bool port_used(const Instr& in, Operand skip, Mux m) {
    for (uint32_t i = 0; i < 4; ++i) {
        const Operand o = Operand(i);
        if (o != skip && reads(in, o) && input(in, o).mux == m) return true;
    }
    return false;
}

// Text output into a caller buffer; n counts the full length
struct Out {
    char* p;
    size_t cap, n = 0;
    void ch(char c) {
        if (n + 1 < cap) p[n] = c;
        ++n;
    }
    void str(const char* s) {
        while (*s) ch(*s++);
    }
    void dec(int64_t v) {
        char t[24];
        int k = 0;
        uint64_t u = v < 0 ? uint64_t(-v) : uint64_t(v);
        do t[k++] = char('0' + u % 10); while (u /= 10);
        if (v < 0) ch('-');
        while (k) ch(t[--k]);
    }
    void hex(uint64_t v, int digits) {
        str("0x");
        for (int s = 4 * (digits - 1); s >= 0; s -= 4) ch("0123456789abcdef"[(v >> s) & 15]);
    }
    void pad(size_t col) {
        while (n < col) ch(' ');
    }
    size_t done() {
        if (cap) p[n < cap ? n : cap - 1] = 0;
        return n;
    }
};

constexpr const char* kAddNames[] = {
    "fadd", "faddnf", "vfpack", "add", "sub", "fsub", "min", "max", "umin", "umax", "shl", "shr",
    "asr", "ror", "fmin", "fmax", "vfmin", "and", "or", "xor", "vadd", "vsub", "not", "neg",
    "flapush", "flbpush", "flpop", "recip", "setmsf", "setrevf", "nop", "tidx", "eidx", "lr",
    "vfla", "vflna", "vflb", "vflnb", "fxcd", "xcd", "fycd", "ycd", "msf", "revf", "iid", "sampid",
    "barrierid", "tmuwt", "vpmsetup", "vpmwt", "flafirst", "flnafirst", "ldvpmv_in", "ldvpmv_out",
    "ldvpmd_in", "ldvpmd_out", "ldvpmp", "rsqrt", "exp", "log", "sin", "rsqrt2", "ldvpmg_in",
    "ldvpmg_out", "fcmp", "vfmax", "fround", "ftoin", "ftrunc", "ftoiz", "ffloor", "ftouz",
    "fceil", "ftoc", "fdx", "fdy", "stvpmv", "stvpmd", "stvpmp", "itof", "clz", "utof", "vfadd",
    "vfsub", "vfcmp", "vfmov", "vfabs", "vfneg", "vfnab", "fmov", "mov", "vpack", "v8pack",
    "v10pack", "v11fpack", "ballot", "bcastf", "alleq", "allfeq", "rotq", "rot", "shuffle",
    "setnnmode_uu", "setnnmode_su", "setnnmode_us", "setnnmode_ss",
};
static_assert(sizeof(kAddNames) / sizeof(kAddNames[0]) == size_t(AddOp::kCount));

constexpr const char* kMulNames[] = {
    "add", "sub", "umul24", "vfmul", "smul24", "multop", "fmov", "mov", "nop", "fmul", "v8dot",
    "ftounorm16", "ftosnorm16", "vftounorm8", "vftosnorm8", "funpackunormlo", "funpackunormhi",
    "funpacksnormlo", "funpacksnormhi", "vftounorm10lo", "vftounorm10hi",
};
static_assert(sizeof(kMulNames) / sizeof(kMulNames[0]) == size_t(MulOp::kCount));

constexpr const char* kUnpackNames[] = {"", ".abs", ".l", ".h", ".sat", ".nsat", ".max0", ".ff",
                                        ".ll", ".hh", ".swp", ".ul", ".uh", ".il", ".ih"};
constexpr const char* kPackNames[] = {"", ".l", ".h"};
constexpr const char* kCondNames[] = {"", ".ifa", ".ifb", ".ifna", ".ifnb"};
constexpr const char* kPushNames[] = {"", ".pushz", ".pushn", ".pushc"};
constexpr const char* kUpdateNames[] = {".andz", ".andnz", ".nornz", ".norz", ".andn", ".andnn",
                                        ".nornn", ".norn", ".andc", ".andnc", ".nornc", ".norc"};
constexpr const char* kMagicLow[] = {"r0", "r1", "r2", "r3", "r4", "r5", "-", "tlb", "tlbu",
                                     "unifa", "tmul", "tmud", "tmua", "tmuau", "vpm", "vpmu",
                                     "sync", "syncu", "syncb", "recip", "rsqrt", "exp", "log",
                                     "sin", "rsqrt2"};
constexpr const char* kMagicTmu[] = {"tmuc", "tmus", "tmut", "tmur", "tmui", "tmub", "tmudref",
                                     "tmuoff", "tmuscm", "tmusf", "tmuslod", "tmuhs", "tmuhscm",
                                     "tmuhsf", "tmuhslod"};

const char* magic_name(bool v71, uint32_t w) {
    if (v71 && w == waddr::kQuad) return "quad";
    if (w == 55) return v71 ? "rep" : "r5rep";
    if (w <= waddr::kRsqrt2) return kMagicLow[w];
    if (w >= waddr::kTmuc && w <= waddr::kTmuhslod) return kMagicTmu[w - waddr::kTmuc];
    return nullptr;
}

void put_flags(Out& o, Cond c, PushFlag p, UpdateFlag u, bool cond) {
    if (cond) o.str(kCondNames[uint32_t(c)]);
    o.str(kPushNames[uint32_t(p)]);
    if (u != UpdateFlag::kNone) o.str(kUpdateNames[uint32_t(u) - 4]);
}

void put_waddr(Out& o, bool v71, uint32_t w, bool magic) {
    if (!magic) {
        o.str("rf");
        o.dec(w);
    } else if (const char* s = magic_name(v71, w)) {
        o.str(s);
    } else {
        o.str("waddr UNKNOWN ");
        o.dec(w);
    }
}

void put_imm(Out& o, uint8_t index) {
    const int32_t v = int32_t(small_imm_value(index));
    if (v >= -16 && v <= 15) o.dec(v);
    else o.hex(uint32_t(v), 8);
}

void put_src(Out& o, bool v71, const Instr& in, Operand which) {
    const Input& x = input(in, which);
    if (v71) {
        if (in.sig & kSmimmOf[uint32_t(which)]) put_imm(o, x.raddr);
        else o.str("rf"), o.dec(x.raddr);
    } else if (x.mux == Mux::kA) {
        o.str("rf");
        o.dec(in.raddr_a);
    } else if (x.mux == Mux::kB) {
        if (in.sig & sig::kSmimmB) put_imm(o, in.raddr_b);
        else o.str("rf"), o.dec(in.raddr_b);
    } else {
        o.ch('r');
        o.dec(uint32_t(x.mux));
    }
    o.str(kUnpackNames[uint32_t(x.unpack)]);
}

template <class Op> void put_alu(Out& o, bool v71, const Instr& in, const Alu<Op>& x, Operand first) {
    const bool dst = has_dst(x.op);
    const int n = num_src(x.op);
    if (dst) {
        put_waddr(o, v71, x.waddr, x.magic);
        o.str(kPackNames[uint32_t(x.pack)]);
    }
    if (n >= 1) {
        if (dst) o.str(", ");
        put_src(o, v71, in, first);
    }
    if (n >= 2) {
        o.str(", ");
        put_src(o, v71, in, Operand(uint32_t(first) + 1));
    }
}

void put_sig_addr(Out& o, bool v71, const Instr& in) {
    if (!in.sig_magic) {
        o.str(".rf");
        o.dec(in.sig_addr);
    } else if (const char* s = magic_name(v71, in.sig_addr)) {
        o.ch('.');
        o.str(s);
    } else {
        o.str(".UNKNOWN");
        o.dec(in.sig_addr);
    }
}

void put_branch(Out& o, const Branch& b) {
    constexpr const char* conds[] = {"", ".a0", ".na0", ".alla", ".anyna", ".anya", ".allna"};
    constexpr const char* msf[] = {"", "p", "q"};
    o.ch('b');
    if (b.ub) o.ch('u');
    o.str(conds[uint32_t(b.cond)]);
    o.str(msf[uint32_t(b.msfign)]);
    switch (b.bdi) {
    case BranchDest::kAbs: o.str("  zero_addr+"), o.hex(uint32_t(b.offset), 8); break;
    case BranchDest::kRel: o.str("  "), o.dec(b.offset); break;
    case BranchDest::kLinkReg: o.str("  lri"); break;
    case BranchDest::kRegfile: o.str("  rf"), o.dec(b.raddr_a); break;
    }
    if (!b.ub) return;
    switch (b.bdu) {
    case BranchDest::kAbs: o.str(", a:unif"); break;
    case BranchDest::kRel: o.str(", r:unif"); break;
    case BranchDest::kLinkReg: o.str(", lri"); break;
    case BranchDest::kRegfile: o.str(", rf"), o.dec(b.raddr_a); break;
    }
}

bool ver_ok(uint32_t ver) { return ver == kVer42 || ver == kVer71; }

} // namespace

bool small_imm_index(uint32_t value, uint8_t& index) {
    for (uint8_t i = 0; i < 48; ++i)
        if (small_imm_value(i) == value) return index = i, true;
    return false;
}

// Index 0-31 the integers 0..15, -16..-1; 32-47 the floats 2^-8..2^7 (Mesa qpu_pack.c)
uint32_t small_imm_value(uint8_t index) {
    if (index < 32) return uint32_t(int32_t(uint32_t(index) << 27) >> 27);
    return (uint32_t(index) + 87) << 23;
}

int num_src(AddOp op) {
    switch (op) {
    case AddOp::kNop: case AddOp::kTidx: case AddOp::kEidx: case AddOp::kLr: case AddOp::kVfla:
    case AddOp::kVflna: case AddOp::kVflb: case AddOp::kVflnb: case AddOp::kFxcd: case AddOp::kXcd:
    case AddOp::kFycd: case AddOp::kYcd: case AddOp::kMsf: case AddOp::kRevf: case AddOp::kIid:
    case AddOp::kSampid: case AddOp::kBarrierid: case AddOp::kTmuwt: case AddOp::kVpmwt:
    case AddOp::kFlafirst: case AddOp::kFlnafirst: case AddOp::kSetnnmodeUU:
    case AddOp::kSetnnmodeSU: case AddOp::kSetnnmodeUS: case AddOp::kSetnnmodeSS:
        return 0;
    case AddOp::kNot: case AddOp::kNeg: case AddOp::kFlapush: case AddOp::kFlbpush:
    case AddOp::kFlpop: case AddOp::kRecip: case AddOp::kSetmsf: case AddOp::kSetrevf:
    case AddOp::kVpmsetup: case AddOp::kLdvpmvIn: case AddOp::kLdvpmvOut: case AddOp::kLdvpmdIn:
    case AddOp::kLdvpmdOut: case AddOp::kLdvpmp: case AddOp::kRsqrt: case AddOp::kExp:
    case AddOp::kLog: case AddOp::kSin: case AddOp::kRsqrt2: case AddOp::kFround:
    case AddOp::kFtoin: case AddOp::kFtrunc: case AddOp::kFtoiz: case AddOp::kFfloor:
    case AddOp::kFtouz: case AddOp::kFceil: case AddOp::kFtoc: case AddOp::kFdx: case AddOp::kFdy:
    case AddOp::kItof: case AddOp::kClz: case AddOp::kUtof: case AddOp::kVfmov: case AddOp::kVfabs:
    case AddOp::kVfneg: case AddOp::kVfnab: case AddOp::kFmov: case AddOp::kMov:
    case AddOp::kBallot: case AddOp::kBcastf: case AddOp::kAlleq: case AddOp::kAllfeq:
        return 1;
    default:
        return 2;
    }
}

int num_src(MulOp op) {
    switch (op) {
    case MulOp::kNop: return 0;
    case MulOp::kAdd: case MulOp::kSub: case MulOp::kUmul24: case MulOp::kVfmul:
    case MulOp::kSmul24: case MulOp::kMultop: case MulOp::kFmul: case MulOp::kV8dot:
        return 2;
    default:
        return 1;
    }
}

bool has_dst(AddOp op) {
    switch (op) {
    case AddOp::kNop: case AddOp::kStvpmv: case AddOp::kStvpmd: case AddOp::kStvpmp:
    case AddOp::kSetnnmodeUU: case AddOp::kSetnnmodeSU: case AddOp::kSetnnmodeUS:
    case AddOp::kSetnnmodeSS:
        return false;
    default:
        return true;
    }
}

bool has_dst(MulOp op) { return op != MulOp::kNop; }

// Reserved magic waddrs (Mesa compiler/qpu_validate.c): 4.2 10, 14-15, 25-31, 47-54, 56-63;
// 7.1 also loses the accumulators 0-4, the SFU addresses 19-24 and 55
bool magic_waddr_valid(uint32_t ver, uint8_t w) {
    if (w > 63 || w == 10 || w == 14 || w == 15 || (w >= 25 && w <= 31) || (w >= 47 && w <= 54))
        return false;
    if (ver >= kVer71) return w > 4 && (w < 19 || w > 24) && w < 55;
    return w <= 55;
}

const char* name(AddOp op) { return op < AddOp::kCount ? kAddNames[uint32_t(op)] : "?"; }
const char* name(MulOp op) { return op < MulOp::kCount ? kMulNames[uint32_t(op)] : "?"; }

bool set_src(uint32_t ver, Instr& in, Operand which, Src s) {
    Input& x = input(in, which);
    if (ver == kVer71) {
        const uint32_t flag = kSmimmOf[uint32_t(which)];
        if (s.kind == Src::Kind::kAcc || s.index > 63) return false;
        if (s.kind == Src::Kind::kImm) {
            if (s.index >= 48 || (in.sig & sig::kSmimm & ~flag)) return false;
            in.sig |= flag;
        } else {
            in.sig &= ~flag;
        }
        x.raddr = s.index;
        return true;
    }
    if (ver != kVer42) return false;
    const bool used_a = port_used(in, which, Mux::kA), used_b = port_used(in, which, Mux::kB);
    if ((in.sig & sig::kSmimmB) && !used_b) in.sig &= ~sig::kSmimmB;  // stale immediate
    const bool imm = in.sig & sig::kSmimmB;
    switch (s.kind) {
    case Src::Kind::kAcc:
        if (s.index > 5) return false;
        x.mux = Mux(s.index);
        return true;
    case Src::Kind::kImm:
        if (s.index >= 48 || (used_b && (!imm || in.raddr_b != s.index))) return false;
        in.sig |= sig::kSmimmB;
        in.raddr_b = s.index;
        x.mux = Mux::kB;
        return true;
    case Src::Kind::kRf:
        if (s.index > 63) return false;
        if (used_a && in.raddr_a == s.index) x.mux = Mux::kA;
        else if (used_b && !imm && in.raddr_b == s.index) x.mux = Mux::kB;
        else if (!used_a) in.raddr_a = s.index, x.mux = Mux::kA;
        else if (!used_b) in.raddr_b = s.index, x.mux = Mux::kB;
        else return false;
        return true;
    }
    return false;
}

const char* check(uint32_t ver, const Instr& in) {
    if (!ver_ok(ver)) return "unsupported V3D version";
    if (in.is_branch) return nullptr;
    if (has_dst(in.add.op) && in.add.magic && !magic_waddr_valid(ver, in.add.waddr))
        return "add writes a reserved magic waddr";
    if (has_dst(in.mul.op) && in.mul.magic && !magic_waddr_valid(ver, in.mul.waddr))
        return "mul writes a reserved magic waddr";
    if ((in.sig & sig::kWritesAddr) && in.sig_magic && !magic_waddr_valid(ver, in.sig_addr))
        return "signal writes a reserved magic waddr";
    if (ver == kVer42) {
        if ((in.sig & sig::kSmimmB) && in.raddr_b >= 48) return "small immediate index out of range";
        return nullptr;
    }
    for (uint32_t i = 0; i < 4; ++i) {
        if (!(in.sig & kSmimmOf[i])) continue;
        if (input(in, Operand(i)).raddr >= 48) return "small immediate index out of range";
        if (!reads(in, Operand(i))) return "small immediate on an operand the op does not read";
    }
    return nullptr;
}

bool encode(uint32_t ver, const Instr& in, uint64_t& word, const char** err) {
    if (const char* why = check(ver, in)) return fail(err, why);
    const bool v71 = ver == kVer71;
    uint64_t w = 0;
    if (in.is_branch) {
        if (!branch_encode(in.br, w, err)) return false;
        word = w;
        return true;
    }
    if (in.add.op >= AddOp::kCount || in.mul.op >= MulOp::kCount) return fail(err, "bad op");
    if (in.add.waddr > 63 || in.mul.waddr > 63 || in.sig_addr > 63 || in.raddr_a > 63 || in.raddr_b > 63)
        return fail(err, "address field out of range");
    uint32_t sigs = in.sig, code, flags;
    if (!add_encode(v71, in, sigs, w, err) || !mul_encode(v71, in, w, err)) return false;
    if (!sig_encode(v71, sigs, code)) return fail(err, "signal combination not encodable on this version");
    if (sigs & sig::kWritesAddr) {
        const Instr none;
        if (in.add.cond != none.add.cond || in.add.pf != none.add.pf || in.add.uf != none.add.uf ||
            in.mul.cond != none.mul.cond || in.mul.pf != none.mul.pf || in.mul.uf != none.mul.uf)
            return fail(err, "signals writing an address leave no room for flags");
        flags = in.sig_addr | (in.sig_magic ? 1u << 6 : 0);
    } else if (!flags_encode(in, flags)) {
        return fail(err, "condition/flag combination not encodable");
    }
    w |= put(code, kSigLo) | put(flags, kCondLo);
    if (!v71) w |= put(in.raddr_a, kRaddrALo) | put(in.raddr_b, kRaddrBLo);
    word = w;
    return true;
}

bool decode(uint32_t ver, uint64_t w, Instr& out) {
    if (!ver_ok(ver)) return false;
    const bool v71 = ver == kVer71;
    out = Instr{};
    if (get(w, kMulOpLo, 6) == 0) {
        out.is_branch = true;
        return get(w, 56, 2) == 2 && branch_decode(w, out.br);
    }
    if (!sig_decode(v71, get(w, kSigLo, 5), out.sig)) return false;
    const uint32_t cond = get(w, kCondLo, 7);
    if (out.sig & sig::kWritesAddr) {
        out.sig_addr = uint8_t(cond & 63);
        out.sig_magic = cond >> 6;
    } else if (!flags_decode(cond, out)) {
        return false;
    }
    if (!v71) {
        out.raddr_a = uint8_t(get(w, kRaddrALo, 6));
        out.raddr_b = uint8_t(get(w, kRaddrBLo, 6));
    }
    if (!add_decode(v71, w, out) || !mul_decode(v71, w, out)) return false;
    // A small immediate index past the table has no value once an operand reads it
    for (uint32_t i = 0; i < 4; ++i) {
        const Operand o = Operand(i);
        if (!reads(out, o)) continue;
        if (v71 && (out.sig & kSmimmOf[i]) && input(out, o).raddr >= 48) return false;
        if (!v71 && (out.sig & sig::kSmimmB) && input(out, o).mux == Mux::kB && out.raddr_b >= 48) return false;
    }
    return true;
}

size_t disasm(uint32_t ver, const Instr& in, char* buf, size_t cap) {
    Out o{buf, cap};
    const bool v71 = ver == kVer71;
    if (in.is_branch) {
        put_branch(o, in.br);
        return o.done();
    }
    const bool addr = in.sig & sig::kWritesAddr;
    o.str(name(in.add.op));
    put_flags(o, in.add.cond, in.add.pf, in.add.uf, !addr);
    o.ch(' ');
    put_alu(o, v71, in, in.add, Operand::kAddA);
    o.pad(30);
    o.str("; ");
    o.str(name(in.mul.op));
    put_flags(o, in.mul.cond, in.mul.pf, in.mul.uf, !addr);
    if (in.mul.op != MulOp::kNop) {
        o.ch(' ');
        put_alu(o, v71, in, in.mul, Operand::kMulA);
    }
    using namespace sig;
    if (!(in.sig & ~kSmimm)) return o.done();
    o.pad(60);
    if (in.sig & kThrsw) o.str("; thrsw");
    if (in.sig & kLdvary) o.str("; ldvary"), put_sig_addr(o, v71, in);
    if (in.sig & kLdtmu) o.str("; ldtmu"), put_sig_addr(o, v71, in);
    if (in.sig & kLdtlb) o.str("; ldtlb"), put_sig_addr(o, v71, in);
    if (in.sig & kLdtlbu) o.str("; ldtlbu"), put_sig_addr(o, v71, in);
    if (in.sig & kLdunif) o.str("; ldunif");
    if (in.sig & kLdunifrf) o.str("; ldunifrf"), put_sig_addr(o, v71, in);
    if (in.sig & kLdunifa) o.str("; ldunifa");
    if (in.sig & kLdunifarf) o.str("; ldunifarf"), put_sig_addr(o, v71, in);
    if (in.sig & kWrtmuc) o.str("; wrtmuc");
    if (in.sig & kUcb) o.str("; ucb");
    if (in.sig & kRotate) o.str("; rot");
    return o.done();
}

size_t disasm(uint32_t ver, uint64_t word, char* buf, size_t cap) {
    Instr in;
    if (decode(ver, word, in)) return disasm(ver, in, buf, cap);
    Out o{buf, cap};
    o.str("invalid ");
    o.hex(word, 16);
    return o.done();
}

} // namespace fb::v3d::qpu
