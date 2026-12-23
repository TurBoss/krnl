// Intel EU native instruction encoder and decoder, generic over the generation table
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "gen.h"

namespace fb::xe::eu {

Reg grf(uint32_t nr, Type t, uint32_t subnr) {
    Reg r;
    r.file = File::kGrf, r.type = t, r.nr = static_cast<uint8_t>(nr), r.subnr = static_cast<uint8_t>(subnr);
    r.vstride = 8, r.width = 8, r.hstride = 1;
    return r;
}
Reg scalar(Reg r) { return region(r, 0, 1, 0); }
Reg region(Reg r, uint32_t v, uint32_t w, uint32_t h) {
    r.vstride = static_cast<uint8_t>(v), r.width = static_cast<uint8_t>(w), r.hstride = static_cast<uint8_t>(h);
    return r;
}
Reg retype(Reg r, Type t) {
    r.type = t;
    return r;
}
Reg offset(Reg r, uint32_t bytes, uint32_t grf_bytes) {
    const uint32_t b = r.subnr + bytes;
    r.nr = static_cast<uint8_t>(r.nr + b / grf_bytes), r.subnr = static_cast<uint8_t>(b % grf_bytes);
    return r;
}
Reg neg(Reg r) {
    r.neg = !r.neg;
    return r;
}
Reg abs(Reg r) {
    r.abs = true, r.neg = false;
    return r;
}
Reg arf(uint8_t nr, Type t, uint32_t subnr) {
    Reg r;
    r.file = File::kArf, r.type = t, r.nr = nr, r.subnr = static_cast<uint8_t>(subnr);
    r.vstride = 8, r.width = 8, r.hstride = 1;
    return r;
}
Reg null_reg(Type t) { return arf(kArfNull, t); }
Reg flag(uint32_t f) { return scalar(arf(static_cast<uint8_t>(kArfFlag + f / 2), Type::kUW, (f % 2) * 2)); }
Reg acc(Type t) { return arf(kArfAcc, t); }

namespace {

Reg imm(Type t, uint64_t v) {
    Reg r;
    r.file = File::kImm, r.type = t, r.imm = v;
    r.vstride = 0, r.width = 1, r.hstride = 0;
    return r;
}

} // namespace

Reg imm_f(float v) { return imm(Type::kF, __builtin_bit_cast(uint32_t, v)); }
Reg imm_d(int32_t v) { return imm(Type::kD, static_cast<uint32_t>(v)); }
Reg imm_ud(uint32_t v) { return imm(Type::kUD, v); }
// 16-bit immediates are replicated in both halves of the 32-bit field (brw_imm_w / brw_imm_uw).
Reg imm_w(int16_t v) { return imm(Type::kW, static_cast<uint16_t>(v) * 0x10001u); }
Reg imm_uw(uint16_t v) { return imm(Type::kUW, v * 0x10001u); }
Reg imm_v(uint32_t v) { return imm(Type::kV, v); }
Reg imm_uv(uint32_t v) { return imm(Type::kUV, v); }
Reg imm_vf(uint32_t v) { return imm(Type::kVF, v); }
Reg imm_hf(uint16_t v) { return imm(Type::kHF, v * 0x10001u); }
Reg imm_uq(uint64_t v) { return imm(Type::kUQ, v); }
Reg imm_q(int64_t v) { return imm(Type::kQ, static_cast<uint64_t>(v)); }
Reg imm_df(double v) { return imm(Type::kDF, __builtin_bit_cast(uint64_t, v)); }
Reg addr(uint32_t word) { return scalar(arf(kArfAddr, Type::kUW, word * 2)); }
Reg indirect(Reg r, uint32_t addr_word, int32_t bytes, uint32_t span) {
    r.indirect = true, r.addr_subnr = static_cast<uint8_t>(addr_word), r.addr_imm = static_cast<int16_t>(bytes);
    r.span = static_cast<uint16_t>(span);
    return r;
}

namespace {

struct PipeCode {
    Pipe pipe;
    uint8_t gfx125, xe2;
};
constexpr PipeCode kPipeCodes[] = {
    {kPipeNone, 0x00, 0x00}, {kPipeAll, 0x08, 0x08}, {kPipeFloat, 0x10, 0x10}, {kPipeInt, 0x18, 0x18},
    {kPipeLong, 0x50, 0x20}, {kPipeMath, 0xff, 0x28}, {kPipeScalar, 0xff, 0x30},
};

// Two bit mode of an Xe2 RegDist + SBID pair; its meaning depends on the instruction class.
uint32_t xe2_pair_mode(const Swsb& s, Op op) {
    if (op == Op::kDpas) return s.mode & kSbidSet ? 1 : s.mode & kSbidDst ? 3 : 2;
    if (s.mode & kSbidSet) return s.pipe == kPipeInt ? 3 : s.pipe == kPipeFloat ? 2 : 1;
    return s.pipe == kPipeAll ? 3 : s.mode & kSbidDst ? 1 : 2;
}

} // namespace

uint32_t swsb_encode(const Swsb& s, Op op, const Gen& g) {
    const bool xe2 = g.swsb == SwsbModel::kXe2;
    if (!s.mode) {
        if (g.swsb == SwsbModel::kGfx12) return s.regdist;
        for (const PipeCode& c : kPipeCodes)
            if (c.pipe == s.pipe) return (xe2 ? c.xe2 : c.gfx125) | s.regdist;
        return s.regdist;
    }
    if (s.regdist)
        return xe2 ? xe2_pair_mode(s, op) << 8 | static_cast<uint32_t>(s.regdist) << 5 | s.sbid
                   : 0x80u | static_cast<uint32_t>(s.regdist) << 4 | s.sbid;
    if (xe2) return s.sbid | (s.mode & kSbidSet ? 0xc0u : s.mode & kSbidDst ? 0x80u : 0xa0u);
    return s.sbid | (s.mode & kSbidSet ? 0x40u : s.mode & kSbidDst ? 0x20u : 0x30u);
}

Swsb swsb_decode(uint32_t x, Op op, const Gen& g, bool unordered) {
    Swsb s;
    const bool xe2 = g.swsb == SwsbModel::kXe2;
    if (xe2 && (x >> 8 & 3)) {
        const uint32_t m = x >> 8 & 3;
        s.regdist = x >> 5 & 7, s.sbid = x & 0x1f;
        if (op == Op::kDpas)
            s.mode = m == 1 ? kSbidSet : m == 2 ? kSbidSrc : kSbidDst;
        else if (is_send(op))
            s.mode = kSbidSet, s.pipe = m == 3 ? kPipeInt : m == 2 ? kPipeFloat : kPipeAll;
        else
            s.mode = m == 2 ? kSbidSrc : kSbidDst, s.pipe = m == 3 ? kPipeAll : kPipeNone;
        return s;
    }
    if (xe2 && (x & 0x80)) {
        s.sbid = x & 0x1f, s.mode = (x & 0xe0) == 0x80 ? kSbidDst : (x & 0xe0) == 0xa0 ? kSbidSrc : kSbidSet;
        return s;
    }
    if (!xe2 && (x & 0x80)) { // the pair form does not record DST or SET: the instruction class implies it
        s.regdist = x >> 4 & 7, s.sbid = x & 0xf;
        s.mode = unordered || is_send(op) || op == Op::kMath || op == Op::kDpas ? kSbidSet : kSbidDst;
        return s;
    }
    const uint32_t k = x & 0x70;
    if (!xe2 && (k == 0x20 || k == 0x30 || k == 0x40)) {
        s.sbid = x & 0xf, s.mode = k == 0x20 ? kSbidDst : k == 0x30 ? kSbidSrc : kSbidSet;
        return s;
    }
    s.regdist = x & 7;
    if (g.swsb != SwsbModel::kGfx12)
        for (const PipeCode& c : kPipeCodes)
            if ((xe2 ? c.xe2 : c.gfx125) == (x & 0x78)) s.pipe = c.pipe;
    return s;
}

bool is_send(Op op) { return op == Op::kSend || op == Op::kSendc || op == Op::kSends || op == Op::kSendsc; }
bool is_3src(Op op) {
    return op == Op::kMad || op == Op::kCsel || op == Op::kBfe || op == Op::kBfi2 || op == Op::kDp4a || op == Op::kMadm ||
           op == Op::kAdd3 || op == Op::kBfn || op == Op::kLrp || op == Op::kDpas;
}
bool is_jump(Op op) {
    return op == Op::kJmpi || op == Op::kBrd || op == Op::kBrc || op == Op::kCall || op == Op::kCalla || op == Op::kRet ||
           op == Op::kGoto || op == Op::kJoin;
}
bool is_flow(Op op) {
    return op == Op::kIf || op == Op::kIff || op == Op::kElse || op == Op::kEndif || op == Op::kWhile || op == Op::kBreak ||
           op == Op::kCont || op == Op::kHalt || op == Op::kDo || op == Op::kLabel || is_jump(op);
}
bool is_pseudo(Op op, const Gen& g) { return op == Op::kLabel || (op == Op::kDo && !g.has(Op::kDo)); }
bool is_unordered(const Inst& i, const Gen& g) {
    if (is_send(i.op) || i.op == Op::kDpas) return true;
    if (g.df_math) { // any double operand (unused sources are UD)
        if (i.dst.type == Type::kDF) return true;
        for (const Reg& r : i.src)
            if (r.type == Type::kDF) return true;
    }
    return i.op == Op::kMath && g.swsb != SwsbModel::kXe2;
}

namespace {

int log2_code(uint32_t v, uint32_t max) { // 1 -> 0, 2 -> 1, ... ; -1 if not a power of two up to max
    for (uint32_t c = 0, x = 1; x <= max; ++c, x <<= 1)
        if (x == v) return static_cast<int>(c);
    return -1;
}
constexpr uint8_t stride_of(uint64_t code) { return code ? static_cast<uint8_t>(1u << (code - 1)) : 0; }

// Moves every field between an Inst and its 128 bits, in either direction, so both directions share one description.
struct Codec {
    const Gen& g;
    bool rd;
    uint64_t q[2] = {0, 0};
    const char* err = nullptr;

    bool ok() const { return !err; }
    void fail(const char* why) {
        if (!err) err = why;
    }

    uint64_t get(F f) const {
        const FieldBits& b = g.bits(f);
        uint64_t v = 0;
        for (uint32_t k = 0; k < b.n; ++k) {
            const uint32_t w = b.r[k].hi - b.r[k].lo + 1u;
            v = v << w | (q[b.r[k].lo >> 6] >> (b.r[k].lo & 63) & (w == 64 ? ~0ull : (1ull << w) - 1));
        }
        return v << b.shift;
    }
    uint32_t width(F f) const {
        const FieldBits& b = g.bits(f);
        uint32_t w = b.shift;
        for (uint32_t k = 0; k < b.n; ++k) w += b.r[k].hi - b.r[k].lo + 1u;
        return b.n ? w : 0;
    }
    void put(F f, uint64_t v) {
        const FieldBits& b = g.bits(f);
        if (!b.n) {
            if (v) fail("field does not exist on this generation");
            return;
        }
        if (v & ((1ull << b.shift) - 1)) return fail("misaligned field value");
        const uint32_t w = width(f);
        if (w < 64 && v >> w) return fail("field value out of range");
        v >>= b.shift;
        for (uint32_t k = b.n; k-- > 0;) {
            const uint32_t lo = b.r[k].lo, n = b.r[k].hi - lo + 1u;
            const uint64_t m = (1ull << n) - 1;
            uint64_t& d = q[lo >> 6];
            d = (d & ~(m << (lo & 63))) | (v & m) << (lo & 63);
            v >>= n;
        }
    }
    template <typename T> void io(F f, T& v) {
        if (rd) v = static_cast<T>(get(f));
        else put(f, static_cast<uint64_t>(v));
    }
    template <typename T> void io_signed(F f, T& v, int32_t unit = 1) {
        const uint32_t w = width(f);
        if (!w) {
            if (!rd && v) fail("field does not exist on this generation");
            return;
        }
        if (rd) {
            v = static_cast<T>(static_cast<int64_t>(get(f) << (64 - w)) >> (64 - w)) * unit;
            return;
        }
        const int64_t s = v / unit;
        if (v % unit || s < -(1ll << (w - 1)) || s >= 1ll << (w - 1)) return fail("signed field value out of range");
        put(f, static_cast<uint64_t>(s) & (w == 64 ? ~0ull : (1ull << w) - 1));
    }
    void stride(F f, uint8_t& v, uint32_t max) {
        if (rd) {
            v = stride_of(get(f));
            return;
        }
        const int c = v ? log2_code(v, max) : -1;
        if (v && c < 0) return fail("bad region stride");
        put(f, static_cast<uint64_t>(c + 1));
    }
    void vstride(F f, uint8_t& v) {
        if (rd && get(f) == g.vxh_code) v = kVxH;
        else if (!rd && v == kVxH) put(f, g.vxh_code);
        else stride(f, v, 32);
    }
    void width_code(F f, uint8_t& v) {
        if (rd) {
            v = static_cast<uint8_t>(1u << get(f));
            return;
        }
        const int c = log2_code(v, 16);
        if (c < 0) return fail("bad region width");
        put(f, static_cast<uint64_t>(c));
    }
    void type(F f, Type& t, const int8_t (&codes)[kTypes]) {
        if (rd) {
            const int8_t c = static_cast<int8_t>(get(f));
            for (uint32_t k = 0; k < kTypes; ++k)
                if (codes[k] == c && g.has(static_cast<Type>(k))) {
                    t = static_cast<Type>(k);
                    return;
                }
            return fail("unassigned type code");
        }
        const int8_t c = codes[static_cast<uint32_t>(t)];
        if (c < 0 || !g.has(t)) return fail("operand type not available");
        put(f, static_cast<uint64_t>(c));
    }

    // --- operands of the 1 and 2 source forms ---

    void addressing(F b, Reg& r, bool align16) {
        io(b + kOfAddrMode, r.indirect);
        if (r.indirect) {
            io(b + kOfAddrSub, r.addr_subnr);
            io_signed(b + (align16 ? kOfAddrImm16 : kOfAddrImm), r.addr_imm);
            if (rd) r.file = File::kGrf;
        } else {
            io(b + kOfNr, r.nr);
            io(b + (align16 ? kOfSub16 : kOfSub), r.subnr);
        }
    }
    void file(F b, Reg& r) { // Gfx12 stores GRF / ARF in one bit that indirect addressing reuses
        if (!rd && width(b + kOfFile) == 1) {
            if (!r.indirect) put(b + kOfFile, r.is_grf());
        } else if (!rd || width(b + kOfFile) > 1 || !r.indirect) {
            io(b + kOfFile, r.file);
        }
    }
    void put_dst(Reg d, bool align16) { dst(d, align16); } // fixed operands keep their source region
    void dst(Reg& d, bool align16) {
        if (!rd && d.is_imm()) return fail("immediate destination");
        if (rd) d.indirect = get(F::kDst + kOfAddrMode);
        file(F::kDst, d);
        type(F::kDst + kOfType, d.type, g.types->reg);
        addressing(F::kDst, d, align16);
        if (align16) io(F::kDstMask, d.mask);
        // Byte destinations need stride 2 unless it is a packed byte MOV, the null register included; align16
        // stores stride 1.
        if (!rd && (!d.hstride || align16)) d.hstride = 1;
        if (!rd && !align16 && d.is_null() && type_size(d.type) == 1 && d.hstride == 1) d.hstride = 2;
        stride(F::kDst + kOfHstride, d.hstride, 4);
    }
    void immediate(Reg& r, bool wide) {
        if (!wide) return io(F::kImm, r.imm);
        uint64_t lo = r.imm & 0xffffffff, hi = r.imm >> 32;
        io(F::kImm64Lo, lo), io(F::kImm64Hi, hi);
        if (rd) r.imm = hi << 32 | lo;
    }
    void src(F b, Reg& r, uint32_t exec, bool align16, bool wide_imm = false) {
        const bool flag = g.bits(b + kOfIsImm).n;
        if (flag) {
            bool im = r.is_imm();
            io(b + kOfIsImm, im);
            if (im) r.file = File::kImm;
        }
        if (rd && !r.is_imm()) r.indirect = get(b + kOfAddrMode);
        if (!flag || !r.is_imm()) file(b, r);
        if (r.is_imm()) {
            type(b + kOfType, r.type, g.types->imm);
            if (rd) r.indirect = false, r.width = 1;
            return immediate(r, wide_imm || type_size(r.type) == 8);
        }
        type(b + kOfType, r.type, g.types->reg);
        addressing(b, r, align16);
        io(b + kOfAbs, r.abs), io(b + kOfNeg, r.neg);
        if (align16) {
            io(b + kOfSwizzle, r.swizzle);
            if (!rd && r.vstride == 8) r.vstride = 4; // <8;8,1> describes the same packed rows
            return vstride(b + kOfVstride, r.vstride);
        }
        if (!rd && r.width == 1 && exec == 1 && r.vstride != kVxH) r.vstride = r.hstride = 0;
        stride(b + kOfHstride, r.hstride, 4);
        width_code(b + kOfWidth, r.width);
        vstride(b + kOfVstride, r.vstride);
    }

    // --- instruction forms ---

    void controls(Inst& i) {
        if (!rd && log2_code(i.exec, 32) < 0) return fail("bad execution size");
        uint32_t e = rd ? 0 : static_cast<uint32_t>(log2_code(i.exec, 32));
        io(F::kExec, e);
        if (e > 5) return fail("bad execution size code");
        i.exec = static_cast<uint8_t>(1u << e);
        io(F::kGroup, i.group);
        uint32_t sb = rd ? 0 : swsb_encode(i.swsb, i.op, g);
        io(F::kSwsb, sb);
        if (rd) i.swsb = swsb_decode(sb, i.op, g);
        io(F::kDebug, i.debug), io(F::kPred, i.pred), io(F::kPredInv, i.pred_inv), io(F::kAtomic, i.atomic);
        io(F::kAlign16, i.align16), io(F::kDdClear, i.dd_clear), io(F::kDdCheck, i.dd_check);
        io(F::kThreadCtrl, i.thread_ctrl), io(F::kMaskEx, i.mask_ex);
    }
    void flag(Inst& i, F sub, F nr) {
        uint32_t s = i.flag % 2, n = i.flag / 2;
        io(sub, s), io(nr, n);
        i.flag = static_cast<uint8_t>(n * 2 + s);
    }

    void basic(Inst& i, bool two) {
        io(F::kNoMask, i.nomask), io(F::kSat, i.sat), io(F::kAccWr, i.acc_wr);
        flag(i, F::kFlagSub, F::kFlagNr);
        const bool wide = i.op == Op::kDim;
        const bool imm64 = !two && (rd ? false : i.src[0].is_imm() && type_size(i.src[0].type) == 8);
        if (i.op == Op::kSync) {
            io(F::kSyncFn, i.cmod);
            if (!rd && i.src[0].is_null()) return; // no operand
            if (!rd && !i.src[0].is_imm()) return fail("SYNC takes an SBID mask immediate");
            return src(F::kSrc0, i.src[0], i.exec, false);
        }
        dst(i.dst, i.align16);
        src(F::kSrc0, i.src[0], i.exec, i.align16, wide);
        if (two) {
            if (!rd && i.src[0].is_imm()) return fail("immediate src0 in a two-source instruction");
            if (!rd && i.src[1].file == File::kArf && i.src[1].nr == kArfAcc && !i.src[1].indirect)
                return fail("accumulator as src1");
            src(F::kSrc1, i.src[1], i.exec, i.align16);
        } else if (!rd && g.bits(F::kSrc1 + kOfFile).n == 1 && width(F::kSrc1 + kOfFile) == 2) {
            // Before Gfx12 a 32-bit immediate sits in src1, which must repeat its type; WAIT has a null src1.
            if (i.src[0].is_imm() && !imm64)
                put(F::kSrc1 + kOfType, static_cast<uint64_t>(g.types->imm[static_cast<uint32_t>(i.src[0].type)]));
            if (i.op == Op::kWait) {
                Reg n = null_reg(Type::kF);
                src(F::kSrc1, n, i.exec, false);
            }
        }
        if (i.op == Op::kMath) {
            io(F::kMathFn, i.cmod);
        } else if (g.flow == FlowModel::kXe && !two && i.src[0].is_imm() && type_size(i.src[0].type) == 8) {
            if (!rd && i.cmod) fail("condition modifier with a 64-bit immediate"); // the immediate covers the field
        } else {
            io(F::kCmod, i.cmod);
        }
    }

    void ternary_src(F b, Reg& r, bool modifiers, bool has_vstride) {
        bool im = r.is_imm();
        if (!rd && im && !g.bits(b + kTfIsImm).n) return fail("immediate not allowed in this 3-source operand");
        if (!rd && r.indirect) return fail("indirect 3-source operand");
        io(b + kTfIsImm, im);
        if (im) {
            r.file = File::kImm;
            uint64_t v = r.imm & 0xffff; // replicated like other 16-bit immediates
            if (!rd && type_size(r.type) != 2) return fail("3-source immediates are 16 bits wide");
            io(b + kTfImm, v);
            if (rd) r.imm = v * 0x10001u, r.width = 1;
            return;
        }
        if (g.bits(b + kTfFile).n) {
            bool gr = r.is_grf();
            io(b + kTfFile, gr);
            r.file = gr ? File::kGrf : File::kArf;
        } else if (g.bits(b + kTfArf).n) {
            bool ar = !r.is_grf();
            io(b + kTfArf, ar);
            r.file = ar ? File::kArf : File::kGrf;
        } else if (rd) {
            r.file = File::kGrf;
        } else if (!r.is_grf()) {
            return fail("3-source operand must be a GRF");
        }
        io(b + kTfNr, r.nr), io(b + kTfSub, r.subnr);
        if (modifiers) io(b + kTfAbs, r.abs), io(b + kTfNeg, r.neg);
        stride(b + kTfHstride, r.hstride, 4);
        if (has_vstride) ternary_vstride(b + kTfVstride, r);
    }
    void ternary_vstride(F f, Reg& r) { // codes 0..3: 0, 1 (2 before Gfx12), 4, 8; the row width is implied
        const uint8_t narrow = g.flow == FlowModel::kXe ? 1 : 2;
        if (rd) {
            const uint64_t c = get(f);
            r.vstride = c == 0 ? 0 : c == 1 ? narrow : c == 2 ? 4 : 8;
            r.width = r.hstride && r.vstride >= r.hstride ? static_cast<uint8_t>(r.vstride / r.hstride) : 1;
            return;
        }
        const int c = r.vstride == 0 ? 0 : r.vstride == narrow ? 1 : r.vstride == 4 ? 2
                      : r.vstride == 8 || r.vstride == 16 ? 3 : -1;
        if (c < 0) return fail("bad 3-source vertical stride");
        put(f, static_cast<uint64_t>(c));
    }
    void ternary_type(F f, Type& t, bool fl) {
        if (rd) {
            const int8_t k = (fl ? g.types->three_float : g.types->three_int)[get(f) & 7];
            if (k < 0 || !g.has(static_cast<Type>(k))) return fail("unassigned 3-source type code");
            t = static_cast<Type>(k);
            return;
        }
        if (type_is_float(t) != fl) return fail("3-source types mix float and integer");
        type(f, t, g.types->three);
    }
    void ternary(Inst& i) {
        io(F::kNoMask, i.nomask), io(F::kAccWr, i.acc_wr);
        flag(i, F::kTFlagSub, F::kTFlagNr);
        Reg& d = i.dst;
        if (!rd && (d.is_imm() || d.indirect)) return fail("bad 3-source destination");
        const bool bfn = i.op == Op::kBfn;
        if (bfn) {
            uint32_t c = i.cmod == kCmNone ? 0 : i.cmod == kCmZ ? 1 : i.cmod == kCmG ? 2 : i.cmod == kCmL ? 3 : 4;
            if (c > 3) return fail("condition modifier not available on BFN");
            io(F::kBfnCmod, c), io(F::kBfnFn, i.bfn);
            i.cmod = c == 0 ? kCmNone : c == 1 ? kCmZ : c == 2 ? kCmG : kCmL;
            if (!rd && i.sat) return fail("BFN has no saturation");
        } else {
            io(F::kCmod, i.cmod), io(F::kSat, i.sat);
        }
        if (!g.align1_3src) return ternary16(i);
        bool fl = type_is_float(d.type);
        io(F::kTExec, fl);
        if (g.bits(F::kTDstFile).n) {
            bool gr = d.is_grf();
            io(F::kTDstFile, gr);
            d.file = gr ? File::kGrf : File::kArf;
        } else {
            bool ar = !d.is_grf();
            io(F::kTDstArf, ar);
            d.file = ar ? File::kArf : File::kGrf;
        }
        io(F::kTDstNr, d.nr), io(F::kTDstSub, d.subnr);
        ternary_type(F::kTDstType, d.type, fl);
        ternary_type(F::kT0 + kTfType, i.src[0].type, fl);
        ternary_type(F::kT1 + kTfType, i.src[1].type, fl);
        ternary_type(F::kT2 + kTfType, i.src[2].type, fl);
        if (i.op == Op::kDpas) return systolic(i);
        bool wide = d.hstride == 2;
        if (!rd && d.hstride > 2) return fail("bad 3-source destination stride");
        io(F::kTDstHstride, wide);
        d.hstride = wide ? 2 : 1;
        if (!rd && i.src[0].is_imm() && i.src[2].is_imm() && g.flow != FlowModel::kXe)
            return fail("two immediates in a 3-source instruction");
        ternary_src(F::kT0, i.src[0], !bfn, true);
        ternary_src(F::kT1, i.src[1], !bfn, true);
        ternary_src(F::kT2, i.src[2], !bfn, false);
        // src2 has no vertical stride: the region is a scalar or one row with the horizontal stride
        if (rd && !i.src[2].is_imm()) i.src[2].width = i.src[2].hstride ? 8 : 1, i.src[2].vstride = static_cast<uint8_t>(8 * i.src[2].hstride);
    }
    void systolic(Inst& i) {
        static constexpr uint8_t kDepth[] = {16, 2, 4, 8};
        uint32_t rc = i.rcount - 1u, sd = 4;
        for (uint32_t k = 0; k < 4; ++k)
            if (kDepth[k] == i.sdepth) sd = k;
        if (!rd && (rc > 7 || sd > 3)) return fail("bad systolic depth or repeat count");
        io(F::kDpasRcount, rc), io(F::kDpasSdepth, sd), io(F::kDpasSub1, i.sub1), io(F::kDpasSub2, i.sub2);
        i.rcount = static_cast<uint8_t>(rc + 1), i.sdepth = kDepth[sd & 3];
        for (uint32_t s = 0; s < 3; ++s) {
            const F b = s == 0 ? F::kT0 : s == 1 ? F::kT1 : F::kT2;
            Reg& r = i.src[s];
            if (!rd && (r.is_imm() || r.indirect || r.abs || r.neg)) return fail("bad systolic operand");
            bool gr = r.is_grf();
            io(b + kTfFile, gr), io(b + kTfNr, r.nr), io(b + kTfSub, r.subnr);
            if (rd) r.file = gr ? File::kGrf : File::kArf, r.vstride = r.width = 8, r.hstride = 1;
        }
        if (rd) i.dst.hstride = 1;
    }
    void ternary16(Inst& i) { // align16: swizzled GRF vec4s of one type; Gfx8 and 9 mark HF src1 and src2
        if (!rd && !i.align16) return fail("3-source instructions need align16 access");
        Reg& d = i.dst;
        bool mrf = d.file == File::kMrf;
        if (rd) d.hstride = 1;
        else if (!d.is_grf() && !mrf) return fail("3-source destination must be a GRF");
        if (rd || mrf) io(F::kTDstMrf, mrf);
        d.file = mrf ? File::kMrf : File::kGrf;
        io(F::kTDstNr, d.nr), io(F::kTDstSub16, d.subnr), io(F::kTDstMask, d.mask);
        const bool typed = g.bits(F::kTDstType).n;
        if (typed) {
            type(F::kTDstType, d.type, g.types->three);
            type(F::kTSrcType, i.src[0].type, g.types->three);
        } else if (!rd && (d.type != Type::kF || i.src[0].type != Type::kF)) {
            return fail("3-source instructions are float only");
        } else if (rd) {
            d.type = i.src[0].type = Type::kF;
        }
        for (uint32_t s = 0; s < 3; ++s) {
            const F b = s == 0 ? F::kT0 : s == 1 ? F::kT1 : F::kT2;
            Reg& r = i.src[s];
            if (s) {
                bool half = r.type == Type::kHF;
                if (g.bits(b + kTfHalf).n) {
                    io(b + kTfHalf, half);
                    if (rd) r.type = half ? Type::kHF : i.src[0].type;
                } else if (rd) {
                    r.type = i.src[0].type;
                }
                if (!rd && !half && r.type != i.src[0].type && i.src[0].type != Type::kHF)
                    return fail("3-source types differ");
            }
            if (rd) r.file = File::kGrf, r.vstride = 4;
            else if (!r.is_grf() || r.indirect) return fail("3-source operand must be a GRF");
            io(b + kTfNr, r.nr), io(b + kTfSub16, r.subnr), io(b + kTfAbs, r.abs), io(b + kTfNeg, r.neg);
            io(b + kTfRep, r.rep);
            if (!r.rep) io(b + kTfSwizzle, r.swizzle); // replication ignores the swizzle
        }
    }

    void message(Inst& i) {
        io(F::kSfid, i.sfid), io(F::kEot, i.eot), io(F::kDescReg, i.desc_reg);
        io(F::kExDescReg, i.ex_desc_reg);
        if (i.ex_desc_reg) io(F::kExDescSub, i.ex_desc_sub);
        if (!i.desc_reg) io(F::kDesc, i.desc);
        if (g.flow != FlowModel::kXe) return;
        io(F::kFusion, i.fusion);
        // Xe2 UGM messages always take the surface offset form, which has no ExBSO bit.
        const bool ugm = g.swsb == SwsbModel::kXe2 && i.sfid == kSfidUgm;
        if (!ugm) io(F::kExBso, i.ex_bso);
        if (!i.ex_desc_reg) return io(F::kExDesc, i.ex_desc);
        if (i.ex_bso || ugm) io(F::kSrc1Len, i.src1_len);
        if (!ugm) { // the offset overlaps ExBSO
            if (!rd && i.ex_extra) fail("extended descriptor offset needs an Xe2 UGM message");
            return;
        }
        if (!rd && (i.ex_extra & 0x70fff)) return fail("reserved extended descriptor offset bits set");
        uint32_t x = i.ex_extra >> 19 << 4 | (i.ex_extra >> 12 & 0xf);
        io(F::kExDescExtra, x);
        i.ex_extra = x >> 4 << 19 | (x & 0xf) << 12;
    }
    void payload(F b, Reg& r) { // whole registers; Gfx12 stores neither type nor region
        if (!rd && (r.is_imm() || r.subnr || r.indirect)) return fail("bad send operand");
        bool gr = r.is_grf();
        io(b + kOfFile, gr), io(b + kOfNr, r.nr);
        if (rd) r.file = gr ? File::kGrf : File::kArf, r.vstride = r.width = 8, r.hstride = 1;
    }
    void split_send(Inst& i) {
        if (g.flow == FlowModel::kXe) {
            io(F::kNoMask, i.nomask);
            flag(i, F::kFlagSub, F::kFlagNr);
            payload(F::kDst, i.dst), payload(F::kSrc0, i.src[0]), payload(F::kSrc1, i.src[1]);
            if (!rd && !i.src[0].is_grf()) fail("send payload must be a GRF");
            return message(i);
        }
        io(F::kSsNoMask, i.nomask);
        flag(i, F::kSsFlagSub, F::kSsFlagNr);
        Reg &d = i.dst, &a = i.src[0], &b = i.src[1];
        if (!rd && (d.is_imm() || d.indirect || !a.is_grf() || a.indirect || b.is_imm() || b.indirect || b.subnr))
            return fail("bad send operands");
        bool dg = d.is_grf(), bg = b.is_grf();
        io(F::kSsDstFile, dg), io(F::kSsDstNr, d.nr), io(F::kSsDstSub, d.subnr);
        type(F::kSsDstType, d.type, g.types->reg);
        io(F::kSsSrc0Nr, a.nr), io(F::kSsSrc0Sub, a.subnr), io(F::kSsSrc1File, bg), io(F::kSsSrc1Nr, b.nr);
        Reg* const operands[] = {&d, &a, &b};
        if (rd) {
            d.file = dg ? File::kGrf : File::kArf, a.file = File::kGrf, b.file = bg ? File::kGrf : File::kArf;
            for (Reg* r : operands) r->vstride = r->width = 8, r->hstride = 1;
        }
        message(i);
        if (i.ex_desc_reg) return;
        if (!rd && (i.ex_desc & 0xfc3f)) return fail("reserved extended descriptor bits set");
        uint64_t e = static_cast<uint64_t>(i.ex_desc >> 16) << 4 | (i.ex_desc >> 6 & 0xf);
        io(F::kSsExDesc, e);
        i.ex_desc = static_cast<uint32_t>(e >> 4 << 16 | (e & 0xf) << 6);
    }
    void send(Inst& i) { // single payload before Gfx12: src1 is the descriptor immediate or a0.0
        io(F::kNoMask, i.nomask), io(F::kAccWr, i.acc_wr), io(F::kBaseMrf, i.base_mrf);
        flag(i, F::kFlagSub, F::kFlagNr);
        dst(i.dst, i.align16);
        src(F::kSrc0, i.src[0], i.exec, i.align16);
        if (!rd && i.ex_desc) return fail("extended descriptor needs a split send");
        Reg b = i.desc_reg ? scalar(arf(kArfAddr, Type::kUD)) : imm_ud(0);
        if (rd) {
            io(F::kSrc1 + kOfFile, b.file);
            i.desc_reg = b.file != File::kImm;
        } else {
            put(F::kSrc1 + kOfFile, static_cast<uint64_t>(b.file));
            if (i.desc_reg) src(F::kSrc1, b, i.exec, false);
            else type(F::kSrc1 + kOfType, b.type, g.types->imm);
        }
        const bool reg = i.desc_reg;
        if (!i.desc_reg) io(F::kDesc, i.desc);
        io(F::kSfid, i.sfid), io(F::kEot, i.eot);
        i.desc_reg = reg;
    }

    // Branches from Gfx12 on: JIP and UIP replace the sources. The destination and src0 type of the structured ones
    // are unused; on Gfx12 they repeat the older operand rules, Xe2 reuses a destination bit for BranchCtrl.
    void branch(Inst& i) {
        io(F::kNoMask, i.nomask), io(F::kBranchCtrl, i.branch_ctrl);
        flag(i, F::kFlagSub, F::kFlagNr);
        const bool call = i.op == Op::kCall || i.op == Op::kCalla;
        if (call) { // returns through dst: IP and call mask, two DWords
            if (!rd && (!i.dst.is_grf() || i.dst.indirect)) return fail("CALL needs a GRF for the return address");
            bool gr = i.dst.is_grf();
            io(F::kDst + kOfFile, gr), io(F::kTDstNr, i.dst.nr), io(F::kTDstSub, i.dst.subnr);
            if (rd) i.dst.file = gr ? File::kGrf : File::kArf, i.dst.type = Type::kUD, i.dst.hstride = 1;
        } else if (!rd && !is_jump(i.op) && i.op != Op::kEndif && g.swsb != SwsbModel::kXe2) {
            Reg d = i.op == Op::kCont ? scalar(arf(kArfIp, Type::kUD)) : null_reg(Type::kD);
            dst(d, false);
        }
        if (!rd && (i.op == Op::kEndif || i.op == Op::kBreak || i.op == Op::kCont))
            put(F::kSrc0 + kOfType, static_cast<uint64_t>(g.types->imm[static_cast<uint32_t>(Type::kD)]));
        bool rel = rd || !i.src[0].is_grf();
        io(F::kSrc0 + kOfIsImm, rel);
        if (!rel) { // RET, and the register forms of JMPI, BRD, BRC and CALL
            Reg& r = i.src[0];
            bool gr = true;
            if (!rd && (r.indirect || r.neg || r.abs)) return fail("bad branch target operand");
            type(F::kSrc0 + kOfType, r.type, g.types->reg);
            io(F::kSrc0 + kOfFile, gr), io(F::kSrc0 + kOfNr, r.nr), io(F::kSrc0 + kOfSub, r.subnr);
            r.file = gr ? File::kGrf : File::kArf;
            return;
        }
        if (!rd && i.op == Op::kRet) return fail("RET needs the return address register");
        io_signed(F::kJip, i.jip);
        if (g.fmt(i.op) == Fmt::kBranch2) {
            bool u = true;
            io(F::kSrc1 + kOfIsImm, u);
            io_signed(F::kUip, i.uip);
        }
    }

    void old_branch(Inst& i);

    void run(Inst& i) {
        const Fmt fmt = g.fmt(i.op);
        if (fmt == Fmt::kPlain) return;
        controls(i);
        if (err) return;
        switch (fmt) {
        case Fmt::kOne: return basic(i, false);
        case Fmt::kTwo: return basic(i, true);
        case Fmt::kThree: case Fmt::kDpas: return ternary(i);
        case Fmt::kSend: return send(i);
        case Fmt::kSplitSend: return split_send(i);
        case Fmt::kBranch1: case Fmt::kBranch2: return g.flow == FlowModel::kXe ? branch(i) : old_branch(i);
        default: return fail("opcode does not exist on this generation");
        }
    }
};

// Branches before Gfx12 carry ordinary operands that the hardware requires: the IP register, null or an immediate.
void Codec::old_branch(Inst& i) {
    const FlowModel m = g.flow;
    const Op op = i.op;
    io(F::kNoMask, i.nomask), io(F::kBranchCtrl, i.branch_ctrl);
    flag(i, F::kFlagSub, F::kFlagNr);
    const int32_t unit = op == Op::kJmpi || op == Op::kCall || op == Op::kCalla ? g.jmpi_unit : g.jump_unit;
    const bool two = g.fmt(op) == Fmt::kBranch2, reg = !rd && i.src[0].is_grf();
    const bool call = op == Op::kCall || op == Op::kCalla;
    Reg ip = region(arf(kArfIp, Type::kUD), 4, 1, 0), nul = null_reg(Type::kD), nul1 = scalar(nul);
    if (rd) {
        if (call || op == Op::kRet) {
            dst(i.dst, i.align16);
            if (op == Op::kRet) return src(F::kSrc0, i.src[0], i.exec, i.align16);
        }
        const F target = op == Op::kJmpi || call ? F::kSrc1 : F::kSrc0;
        Reg r;
        io(target + kOfFile, r.file);
        if ((is_jump(op) && r.file == File::kGrf)) return src(target, i.src[0], i.exec, i.align16);
        if (op == Op::kJmpi || call) {
            int32_t v = static_cast<int32_t>(get(F::kImm));
            i.jip = v * unit;
            return;
        }
        if (m == FlowModel::kGfx4 || (m == FlowModel::kGfx6 && op != Op::kBreak && op != Op::kCont && op != Op::kHalt)) {
            io_signed(F::kJump, i.jip, unit);
            io(F::kPop, i.pop);
            return;
        }
        io_signed(F::kJip, i.jip, unit);
        if (two) io_signed(F::kUip, i.uip, unit);
        return;
    }
    Reg zero = imm_d(0), zero_w = imm_w(0);
    if (op == Op::kJmpi || op == Op::kBrd || op == Op::kBrc) {
        if (!rd && !reg && op == Op::kJmpi) zero = imm_d(i.jip / unit);
        put_dst(ip, i.align16);
        if (op == Op::kJmpi) {
            src(F::kSrc0, ip, i.exec, i.align16);
            src(F::kSrc1, reg ? i.src[0] : zero, i.exec, i.align16);
            return;
        }
        if (reg) {
            src(F::kSrc0, i.src[0], i.exec, i.align16);
            put(F::kSrc1 + kOfType, static_cast<uint64_t>(g.types->reg[static_cast<uint32_t>(Type::kD)]));
            return;
        }
        Reg offset = m == FlowModel::kGfx7 ? zero_w : zero;
        src(F::kSrc0, offset, i.exec, false);
        if (!two) put(F::kSrc1 + kOfType, static_cast<uint64_t>(g.types->reg[static_cast<uint32_t>(Type::kD)]));
    } else if (call || op == Op::kRet) {
        if (op == Op::kRet) {
            if (!reg) return fail("RET needs the return address register");
            Reg n = null_reg(Type::kUD);
            dst(n, i.align16);
            return src(F::kSrc0, i.src[0], i.exec, i.align16);
        }
        if (!i.dst.is_grf()) return fail("CALL needs a GRF for the return address");
        dst(i.dst, i.align16);
        Reg r0 = region(null_reg(Type::kD), 2, g.verx10 == 110 ? 4 : 2, 1);
        src(F::kSrc0, r0, i.exec, false);
        if (reg) return src(F::kSrc1, i.src[0], i.exec, i.align16);
        zero = imm_d(i.jip / unit);
        return src(F::kSrc1, zero, i.exec, false);
    } else if (m == FlowModel::kGfx4) {
        if (op == Op::kEndif) {
            put_dst(nul, i.align16), src(F::kSrc0, nul, i.exec, i.align16);
        } else if (op == Op::kDo) {
            Reg n = null_reg(Type::kF);
            put_dst(n, i.align16), src(F::kSrc0, n, i.exec, i.align16), src(F::kSrc1, n, i.exec, i.align16);
            return;
        } else {
            put_dst(ip, i.align16), src(F::kSrc0, ip, i.exec, i.align16);
        }
        src(F::kSrc1, zero, i.exec, false);
    } else if (m == FlowModel::kGfx6 && op != Op::kBreak && op != Op::kCont && op != Op::kHalt) {
        put(F::kDst + kOfFile, 3); // the destination is the jump count immediate
        put(F::kDst + kOfType, static_cast<uint64_t>(g.types->imm[static_cast<uint32_t>(Type::kW)]));
        Reg& n = op == Op::kIf ? nul1 : nul;
        src(F::kSrc0, n, i.exec, i.align16), src(F::kSrc1, n, i.exec, i.align16);
    } else if (m == FlowModel::kGfx6 || m == FlowModel::kGfx7) {
        Reg& d = op == Op::kCont ? ip : op == Op::kIf ? nul1 : nul;
        put_dst(d, i.align16), src(F::kSrc0, d, i.exec, i.align16);
        const bool word = op == Op::kIf || op == Op::kElse || op == Op::kEndif || op == Op::kWhile;
        src(F::kSrc1, word ? zero_w : zero, i.exec, false);
    } else { // Gfx8 to Gfx11: src0 is the JIP immediate
        if (op != Op::kEndif) put_dst(op == Op::kCont ? ip : op == Op::kIf ? nul1 : nul, i.align16);
        src(F::kSrc0, zero, i.exec, false);
        if (!two) put(F::kSrc1 + kOfType, static_cast<uint64_t>(g.types->reg[static_cast<uint32_t>(Type::kD)]));
    }
    if (m == FlowModel::kGfx4 || (m == FlowModel::kGfx6 && op != Op::kBreak && op != Op::kCont && op != Op::kHalt)) {
        io_signed(F::kJump, i.jip, unit);
        if (m == FlowModel::kGfx4) io(F::kPop, i.pop);
        return;
    }
    io_signed(F::kJip, i.jip, unit);
    if (two) io_signed(F::kUip, i.uip, unit);
}

} // namespace

bool encode(const Inst& in, uint64_t out[2], const char** err, const Gen& g) {
    Codec c{g, false};
    Inst i = in;
    if (is_pseudo(i.op, g)) c.fail("pseudo instructions have no encoding");
    else if (!g.has(i.op)) c.fail("opcode does not exist on this generation");
    if (c.ok()) {
        c.q[0] = g.ops->hw[static_cast<uint8_t>(i.op)];
        c.run(i);
    }
    if (!c.ok()) {
        if (err) *err = c.err;
        return false;
    }
    out[0] = c.q[0], out[1] = c.q[1];
    return true;
}

bool decode(const uint64_t in[2], Inst& i, const char** err, const Gen& g) {
    Codec c{g, true, {in[0], in[1]}};
    i = Inst{};
    i.op = static_cast<Op>(g.ops->op_of[in[0] & 0x7f]);
    if (in[0] >> 29 & 1) c.fail("compacted instruction");
    else if (i.op == Op::kIllegal && (in[0] & 0x7f)) c.fail("unassigned opcode");
    else c.run(i);
    // Xe-LPG doubles are out of order by their types: the pair form sets the SBID there too
    if (c.ok() && g.df_math && is_unordered(i, g)) i.swsb = swsb_decode(swsb_encode(i.swsb, i.op, g), i.op, g, true);
    if (!c.ok() && err) *err = c.err;
    return c.ok();
}

namespace {

// Bytes spanned by a region of exec elements starting at subnr.
uint32_t span(const Reg& r, uint32_t exec) {
    const uint32_t s = type_size(r.type);
    if (r.indirect) return r.span;
    // The furthest channel ends the last row, or the one before when that is cut short
    const uint32_t w = r.width ? r.width : 1, row = (exec - 1) / w, end = row * r.vstride + (exec - 1) % w * r.hstride;
    const uint32_t full = row ? (row - 1) * r.vstride + (w - 1) * r.hstride : 0;
    const uint32_t hi = (end > full ? end : full) * s;
    return r.subnr + hi + s;
}

} // namespace

bool dst_grfs(const Inst& i, uint32_t& first, uint32_t& n, const Gen& g) {
    const Reg& d = i.dst;
    const bool call = i.op == Op::kCall || i.op == Op::kCalla;
    if (!d.is_grf() || i.op == Op::kSync || i.op == Op::kNop || (is_flow(i.op) && !call)) return false;
    first = d.nr;
    if (is_send(i.op)) {
        n = i.rlen();
        return n != 0;
    }
    const uint32_t s = type_size(d.type), h = d.hstride ? d.hstride : 1;
    uint32_t bytes = d.indirect ? d.span : d.subnr + ((call ? 2 : i.exec) - 1) * h * s + s;
    if (i.op == Op::kDpas) bytes = d.subnr + i.exec * s * i.rcount;
    n = (bytes + g.grf_bytes - 1) / g.grf_bytes;
    return n != 0;
}

bool src_grfs(const Inst& i, uint32_t s, uint32_t& first, uint32_t& n, const Gen& g) {
    if (s > 2 || i.op == Op::kSync || i.op == Op::kNop) return false;
    const Reg& r = i.src[s];
    if (!r.is_grf() || (is_flow(i.op) && s)) return false;
    first = r.nr;
    if (is_send(i.op)) {
        n = s == 0 ? i.mlen() : s == 1 ? i.ex_mlen() : 0;
        return n != 0;
    }
    uint32_t bytes = span(r, i.exec);
    if (i.op == Op::kPln && s == 1) bytes = r.subnr + i.exec * 8u; // x and y per channel
    if (is_flow(i.op)) bytes = r.subnr + 8; // IP and call mask, or a JIP and UIP pair
    if (i.op == Op::kDpas) // accumulators, then sdepth rows of one GRF, then sdepth dwords per repetition
        bytes = r.subnr + (s == 0 ? i.exec * type_size(r.type) * i.rcount
                                  : s == 1 ? i.sdepth * g.grf_bytes : 4u * i.sdepth * i.rcount);
    n = (bytes + g.grf_bytes - 1) / g.grf_bytes;
    return n != 0;
}

} // namespace fb::xe::eu
