// Intel Gen12 EU native instruction encoder and structured flow control assembler
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "eu.h"
#include "abi/endian.h"

namespace fb::xe::eu {

uint32_t type_size(Type t) {
    switch (t) {
    case Type::kUB: case Type::kB: return 1;
    case Type::kUW: case Type::kW: case Type::kHF: return 2;
    default: return 4;
    }
}

bool type_is_float(Type t) { return t == Type::kF || t == Type::kHF || t == Type::kVF; }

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
Reg offset(Reg r, uint32_t bytes) {
    const uint32_t b = r.subnr + bytes;
    r.nr = static_cast<uint8_t>(r.nr + b / kGrfBytes), r.subnr = static_cast<uint8_t>(b % kGrfBytes);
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

Reg imm(Type t, uint32_t v) {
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
Reg imm_vf(uint32_t v) { return imm(Type::kVF, v); }

uint8_t swsb_encode(const Swsb& s) {
    if (!s.mode) return s.regdist;
    if (s.regdist) return static_cast<uint8_t>(0x80 | s.regdist << 4 | s.sbid);
    return static_cast<uint8_t>(s.sbid | (s.mode & kSbidSet ? 0x40 : s.mode & kSbidDst ? 0x20 : 0x30));
}

bool is_send(Op op) { return op == Op::kSend || op == Op::kSendc; }
bool is_3src(Op op) {
    return op == Op::kMad || op == Op::kCsel || op == Op::kBfe || op == Op::kBfi2 || op == Op::kDp4a || op == Op::kMadm;
}
bool is_flow(Op op) {
    return op == Op::kIf || op == Op::kElse || op == Op::kEndif || op == Op::kWhile || op == Op::kBreak ||
           op == Op::kCont || op == Op::kDo;
}
bool is_unordered(const Inst& i) { return is_send(i.op) || i.op == Op::kMath; }

namespace {

struct Bits {
    uint64_t q[2] = {0, 0};
    void set(unsigned hi, unsigned lo, uint64_t v) {
        for (unsigned b = lo; b <= hi; ++b, v >>= 1) {
            const uint64_t m = 1ull << (b & 63);
            q[b >> 6] = (v & 1) ? q[b >> 6] | m : q[b >> 6] & ~m;
        }
    }
};

int log2_code(uint32_t v, uint32_t max) { // 1 -> 0, 2 -> 1, ... ; -1 if not a power of two up to max
    for (uint32_t c = 0, x = 1; x <= max; ++c, x <<= 1)
        if (x == v) return static_cast<int>(c);
    return -1;
}
int vstride_code(uint32_t v) { return v == 0 ? 0 : log2_code(v, 32) < 0 ? -1 : log2_code(v, 32) + 1; }
int width_code(uint32_t w) { return log2_code(w, 16); }
int hstride_code(uint32_t h) { return h == 0 ? 0 : log2_code(h, 4) < 0 ? -1 : log2_code(h, 4) + 1; }

// gfx12_hw_type (brw_reg_type.c): unsigned n, signed 4 | n, float 8 | n.
int hw_type(Type t, bool immediate) {
    switch (t) {
    case Type::kUB: return immediate ? -1 : 0;
    case Type::kB: return immediate ? -1 : 4;
    case Type::kUW: return 1;
    case Type::kW: return 5;
    case Type::kUD: return 2;
    case Type::kD: return 6;
    case Type::kHF: return 9;
    case Type::kF: return 10;
    case Type::kUV: return immediate ? 0 : -1;
    case Type::kV: return immediate ? 4 : -1;
    case Type::kVF: return immediate ? 8 : -1;
    }
    return -1;
}

// gfx12_hw_3src_type: F/HF are encoded as unsigned sizes with the float execution type.
int hw_3src_type(Type t) {
    switch (t) {
    case Type::kF: return 2;
    case Type::kHF: return 1;
    case Type::kUB: case Type::kB: case Type::kUW: case Type::kW: case Type::kUD: case Type::kD: return hw_type(t, false);
    default: return -1;
    }
}

bool fail(const char** err, const char* why) {
    if (err) *err = why;
    return false;
}

void common(Bits& b, const Inst& i, int exec) {
    b.set(6, 0, static_cast<uint8_t>(i.op));
    b.set(15, 8, swsb_encode(i.swsb));
    b.set(18, 16, static_cast<uint32_t>(exec));
    b.set(19, 19, (i.group / 4) % 2);
    b.set(21, 20, i.group / 8);
    b.set(22, 22, i.flag % 2);
    b.set(23, 23, i.flag / 2);
    b.set(27, 24, i.pred);
    b.set(28, 28, i.pred_inv);
    b.set(31, 31, i.nomask);
    b.set(33, 33, i.acc_wr);
    b.set(34, 34, i.sat);
}

bool set_dst(Bits& b, const Reg& d, const char** err) {
    if (d.is_imm()) return fail(err, "immediate destination");
    const int t = hw_type(d.type, false);
    // A byte destination needs stride 2 unless it is a packed byte MOV; brw_set_dest applies it to null.
    const uint32_t hs = d.is_null() && type_size(d.type) == 1 && d.hstride == 1 ? 2 : d.hstride ? d.hstride : 1;
    int h = hstride_code(hs);
    if (t < 0 || h < 0) return fail(err, "bad destination type or stride");
    if (d.indirect) return fail(err, "indirect destination not supported");
    b.set(50, 50, d.is_grf());
    b.set(39, 36, static_cast<uint32_t>(t));
    b.set(63, 56, d.nr);
    b.set(55, 51, d.subnr);
    b.set(49, 48, static_cast<uint32_t>(h));
    return true;
}

// Source region fields; a width 1 source of a SIMD1 instruction is forced to <0;1,0> like brw_set_src{0,1}.
bool region_codes(const Reg& r, int exec, int& v, int& w, int& h) {
    if (r.width == 1 && exec == 0) {
        v = 0, w = 0, h = 0;
        return true;
    }
    v = vstride_code(r.vstride), w = width_code(r.width), h = hstride_code(r.hstride);
    return v >= 0 && w >= 0 && h >= 0;
}

bool set_src0(Bits& b, const Reg& r, int exec, const char** err) {
    const int t = hw_type(r.type, r.is_imm());
    if (t < 0) return fail(err, "bad src0 type");
    b.set(43, 40, static_cast<uint32_t>(t));
    if (r.is_imm()) {
        b.set(46, 46, 1);
        b.set(127, 96, r.imm);
        return true;
    }
    b.set(44, 44, r.abs);
    b.set(45, 45, r.neg);
    b.set(80, 80, r.indirect);
    if (r.indirect) {
        if (r.addr_imm < 0 || r.addr_imm > 511) return fail(err, "indirect offset out of range"); // as Mesa emits
        b.set(79, 76, r.addr_subnr);
        b.set(75, 66, static_cast<uint16_t>(r.addr_imm) & 0x3ff);
    } else {
        b.set(66, 66, r.is_grf());
        b.set(79, 72, r.nr);
        b.set(71, 67, r.subnr);
    }
    int v, w, h;
    if (!region_codes(r, exec, v, w, h)) return fail(err, "bad src0 region");
    b.set(65, 64, static_cast<uint32_t>(h));
    b.set(83, 81, static_cast<uint32_t>(w));
    b.set(87, 84, static_cast<uint32_t>(v));
    return true;
}

bool set_src1(Bits& b, const Reg& r, int exec, const char** err) {
    const int t = hw_type(r.type, r.is_imm());
    if (t < 0) return fail(err, "bad src1 type");
    if (r.indirect) return fail(err, "indirect src1 not supported");
    if (r.file == File::kArf && r.nr == kArfAcc) return fail(err, "accumulator as src1");
    b.set(91, 88, static_cast<uint32_t>(t));
    if (r.is_imm()) {
        b.set(47, 47, 1);
        b.set(127, 96, r.imm);
        return true;
    }
    b.set(98, 98, r.is_grf());
    b.set(120, 120, r.abs);
    b.set(121, 121, r.neg);
    b.set(111, 104, r.nr);
    b.set(103, 99, r.subnr);
    int v, w, h;
    if (!region_codes(r, exec, v, w, h)) return fail(err, "bad src1 region");
    b.set(97, 96, static_cast<uint32_t>(h));
    b.set(115, 113, static_cast<uint32_t>(w));
    b.set(119, 116, static_cast<uint32_t>(v));
    return true;
}

// to_3src_align1_vstride / hstride for Gfx12.
int vstride_3src(uint32_t v) { return v == 0 ? 0 : v == 1 ? 1 : v == 4 ? 2 : v == 8 || v == 16 ? 3 : -1; }

bool encode_3src(Bits& b, const Inst& i, const char** err) {
    const Reg &d = i.dst, &s0 = i.src[0], &s1 = i.src[1], &s2 = i.src[2];
    if (d.is_imm() || s1.is_imm() || (s0.is_imm() && s2.is_imm())) return fail(err, "bad 3-source operands");
    if (d.indirect || s0.indirect || s1.indirect || s2.indirect) return fail(err, "indirect 3-source operand");
    const bool fl = type_is_float(d.type);
    const int td = hw_3src_type(d.type), t0 = hw_3src_type(s0.type), t1 = hw_3src_type(s1.type),
              t2 = hw_3src_type(s2.type);
    if (td < 0 || t0 < 0 || t1 < 0 || t2 < 0) return fail(err, "bad 3-source type");
    if (type_is_float(s0.type) != fl || type_is_float(s1.type) != fl || type_is_float(s2.type) != fl)
        return fail(err, "3-source types mix float and integer");
    if (d.hstride > 1 || (d.subnr & 7)) return fail(err, "bad 3-source destination region");
    b.set(95, 92, i.cmod);
    b.set(39, 39, fl);
    b.set(50, 50, d.is_grf());
    b.set(63, 56, d.nr);
    b.set(55, 54, d.subnr / 8);
    b.set(48, 48, 0); // dst hstride 1
    b.set(38, 36, static_cast<uint32_t>(td));
    b.set(42, 40, static_cast<uint32_t>(t0));
    b.set(90, 88, static_cast<uint32_t>(t1));
    b.set(82, 80, static_cast<uint32_t>(t2));
    if (s0.is_imm()) {
        b.set(46, 46, 1);
        b.set(79, 64, s0.imm & 0xffff);
    } else {
        const int v = vstride_3src(s0.vstride), h = hstride_code(s0.hstride);
        if (v < 0 || h < 0) return fail(err, "bad 3-source src0 region");
        b.set(66, 66, s0.is_grf());
        b.set(35, 35, static_cast<uint32_t>(v) & 1);
        b.set(43, 43, static_cast<uint32_t>(v) >> 1);
        b.set(65, 64, static_cast<uint32_t>(h));
        b.set(71, 67, s0.subnr);
        b.set(79, 72, s0.nr);
        b.set(44, 44, s0.abs);
        b.set(45, 45, s0.neg);
    }
    {
        const int v = vstride_3src(s1.vstride), h = hstride_code(s1.hstride);
        if (v < 0 || h < 0) return fail(err, "bad 3-source src1 region");
        b.set(98, 98, s1.is_grf());
        b.set(83, 83, static_cast<uint32_t>(v) & 1);
        b.set(91, 91, static_cast<uint32_t>(v) >> 1);
        b.set(97, 96, static_cast<uint32_t>(h));
        b.set(103, 99, s1.subnr);
        b.set(111, 104, s1.file == File::kArf ? kArfAcc : s1.nr);
        b.set(86, 86, s1.abs);
        b.set(87, 87, s1.neg);
    }
    if (s2.is_imm()) {
        b.set(47, 47, 1);
        b.set(127, 112, s2.imm & 0xffff);
    } else {
        const int h = hstride_code(s2.hstride);
        if (h < 0 || !s2.is_grf()) return fail(err, "bad 3-source src2");
        b.set(114, 114, 1);
        b.set(113, 112, static_cast<uint32_t>(h));
        b.set(119, 115, s2.subnr);
        b.set(127, 120, s2.nr);
        b.set(84, 84, s2.abs);
        b.set(85, 85, s2.neg);
    }
    return true;
}

bool encode_send(Bits& b, const Inst& i, const char** err) {
    const Reg &d = i.dst, &p0 = i.src[0], &p1 = i.src[1];
    if (d.is_imm() || d.subnr || d.indirect || p0.file != File::kGrf || p0.subnr || p0.indirect || p1.is_imm() ||
        p1.subnr || p1.indirect)
        return fail(err, "bad send operands");
    if (i.ex_desc & 0x3f) return fail(err, "send extended descriptor bits 5:0 set");
    b.set(50, 50, d.is_grf());
    b.set(63, 56, d.nr);
    b.set(66, 66, 1);
    b.set(79, 72, p0.nr);
    b.set(98, 98, p1.is_grf());
    b.set(111, 104, p1.nr);
    b.set(95, 92, i.sfid);
    b.set(34, 34, i.eot);
    const uint32_t x = i.desc, e = i.ex_desc;
    b.set(123, 122, x >> 30);
    b.set(71, 67, x >> 25 & 0x1f);
    b.set(55, 51, x >> 20 & 0x1f);
    b.set(121, 113, x >> 11 & 0x1ff);
    b.set(91, 81, x & 0x7ff);
    b.set(127, 124, e >> 28);
    b.set(97, 96, e >> 26 & 3);
    b.set(65, 64, e >> 24 & 3);
    b.set(47, 35, e >> 11 & 0x1fff);
    b.set(103, 99, e >> 6 & 0x1f);
    return true;
}

// IF/ELSE/ENDIF/WHILE/BREAK/CONT on Gfx12 as brw_IF et al. emit them: null:D destination (CONT: ip:UD, ENDIF:
// none), ENDIF/BREAK/CONT carry an immediate D src0; JIP sets Src0.IsImm, UIP sets Src1.IsImm.
bool encode_flow(Bits& b, const Inst& i, const char** err) {
    if (i.op != Op::kEndif) {
        Reg d = i.op == Op::kCont ? scalar(arf(kArfIp, Type::kUD)) : null_reg(Type::kD);
        if (!set_dst(b, d, err)) return false;
    }
    if (i.op == Op::kEndif || i.op == Op::kBreak || i.op == Op::kCont)
        b.set(43, 40, static_cast<uint32_t>(hw_type(Type::kD, true)));
    b.set(46, 46, 1);
    b.set(127, 96, static_cast<uint32_t>(i.jip));
    if (i.op != Op::kWhile && i.op != Op::kEndif) {
        b.set(47, 47, 1);
        b.set(95, 64, static_cast<uint32_t>(i.uip));
    }
    return true;
}

} // namespace

bool encode(const Inst& i, uint64_t out[2], const char** err) {
    Bits b;
    const int exec = log2_code(i.exec, 32);
    if (exec < 0) return fail(err, "bad execution size");
    if (i.group % 4 || i.group >= 32) return fail(err, "bad channel group");
    if (i.op == Op::kDo) return fail(err, "DO has no encoding");
    if (i.op == Op::kNop) { // brw_NOP: opcode only
        out[0] = static_cast<uint8_t>(Op::kNop), out[1] = 0;
        return true;
    }
    common(b, i, exec);
    bool ok;
    if (i.op == Op::kSync) {
        b.set(95, 92, i.cmod);
        ok = true;
    } else if (is_send(i.op)) {
        ok = encode_send(b, i, err);
    } else if (is_flow(i.op)) {
        ok = encode_flow(b, i, err);
    } else if (is_3src(i.op)) {
        ok = encode_3src(b, i, err);
    } else {
        b.set(95, 92, i.cmod);
        ok = set_dst(b, i.dst, err) && set_src0(b, i.src[0], exec, err);
        const bool two = i.op != Op::kMov && i.op != Op::kNot && i.op != Op::kFrc && i.op != Op::kRndu &&
                         i.op != Op::kRndd && i.op != Op::kRnde && i.op != Op::kRndz && i.op != Op::kLzd &&
                         i.op != Op::kFbh && i.op != Op::kFbl && i.op != Op::kCbit && i.op != Op::kBfrev;
        if (ok && two) {
            if (i.src[0].is_imm() && i.src[1].is_imm()) return fail(err, "two immediates");
            if (i.src[0].is_imm()) return fail(err, "immediate src0 in a two-source instruction");
            ok = set_src1(b, i.src[1], exec, err);
        }
    }
    if (!ok) return false;
    out[0] = b.q[0], out[1] = b.q[1];
    return true;
}

namespace {

// Bytes spanned by a region of exec elements starting at subnr.
uint32_t span(const Reg& r, uint32_t exec) {
    const uint32_t s = type_size(r.type);
    if (r.indirect) return r.span;
    uint32_t hi = 0;
    for (uint32_t k = 0; k < exec; ++k) {
        const uint32_t w = r.width ? r.width : 1;
        const uint32_t o = (k / w) * r.vstride * s + (k % w) * r.hstride * s;
        if (o > hi) hi = o;
    }
    return r.subnr + hi + s;
}

} // namespace

bool dst_grfs(const Inst& i, uint32_t& first, uint32_t& n) {
    const Reg& d = i.dst;
    if (!d.is_grf() || i.op == Op::kSync || i.op == Op::kNop || is_flow(i.op)) return false;
    first = d.nr;
    if (is_send(i.op)) {
        n = i.rlen();
        return n != 0;
    }
    const uint32_t s = type_size(d.type), h = d.hstride ? d.hstride : 1;
    n = (d.subnr + (i.exec - 1) * h * s + s + kGrfBytes - 1) / kGrfBytes;
    return true;
}

bool src_grfs(const Inst& i, uint32_t s, uint32_t& first, uint32_t& n) {
    if (s > 2 || i.op == Op::kSync || i.op == Op::kNop || is_flow(i.op)) return false;
    const Reg& r = i.src[s];
    if (!r.is_grf() && !(r.indirect && r.file != File::kImm)) return false;
    first = r.nr;
    if (is_send(i.op)) {
        n = s == 0 ? i.mlen() : s == 1 ? i.ex_mlen() : 0;
        return n != 0 && r.is_grf();
    }
    n = (span(r, i.exec) + kGrfBytes - 1) / kGrfBytes;
    return n != 0;
}

namespace {

constexpr int32_t kInstBytes = 16;

// brw_find_next_block_end(): the enclosing ENDIF/ELSE/HALT or WHILE that jumps back over start.
int32_t next_block_end(const gpu::Vec<Inst>& p, const gpu::Vec<int32_t>& at, uint32_t start,
                       const gpu::Vec<uint32_t>& do_of) {
    int depth = 0;
    for (uint32_t k = start + 1; k < p.size(); ++k) {
        switch (p[k].op) {
        case Op::kIf: ++depth; break;
        case Op::kEndif:
            if (!depth) return at[k];
            --depth;
            break;
        case Op::kWhile:
            if (do_of[k] > start) break; // sibling loop
            if (!depth) return at[k];
            break;
        case Op::kElse:
            if (!depth) return at[k];
            break;
        default: break;
        }
    }
    return -1;
}

} // namespace

const char* assemble(gpu::Vec<Inst>& p, gpu::Vec<uint32_t>& out) {
    const uint32_t n = static_cast<uint32_t>(p.size());
    gpu::Vec<int32_t> at;          // byte offset of each instruction (DO takes no space)
    gpu::Vec<uint32_t> do_of, stk; // WHILE -> matching DO index; open IF/ELSE/DO stack
    gpu::Vec<uint32_t> loop_of;    // BREAK/CONT -> WHILE index
    if (!at.resize(n + 1) || !do_of.resize(n) || !loop_of.resize(n)) return "out of memory";
    int32_t pos = 0;
    for (uint32_t k = 0; k < n; ++k) {
        at[k] = pos;
        if (p[k].op != Op::kDo) pos += kInstBytes;
    }
    at[n] = pos;
    // Match IF/ELSE/ENDIF and DO/WHILE (patch_IF_ELSE, brw_WHILE).
    gpu::Vec<uint32_t> else_of;
    if (!else_of.resize(n)) return "out of memory";
    for (uint32_t k = 0; k < n; ++k) {
        const Op op = p[k].op;
        if (op == Op::kIf || op == Op::kDo) {
            if (!stk.push(k)) return "out of memory";
            else_of[k] = ~0u;
        } else if (op == Op::kElse) {
            if (stk.empty() || p[stk.back()].op != Op::kIf || else_of[stk.back()] != ~0u) return "ELSE without IF";
            else_of[stk.back()] = k;
        } else if (op == Op::kEndif) {
            if (stk.empty() || p[stk.back()].op != Op::kIf) return "ENDIF without IF";
            const uint32_t f = stk.back(), e = else_of[f];
            stk.pop();
            Inst& i = p[f];
            if (e == ~0u) {
                i.jip = i.uip = at[k] - at[f];
            } else {
                i.jip = at[e] + kInstBytes - at[f];
                i.uip = at[k] - at[f];
                p[e].jip = p[e].uip = at[k] - at[e];
                p[e].exec = i.exec;
            }
            p[k].exec = i.exec;
        } else if (op == Op::kWhile) {
            if (stk.empty() || p[stk.back()].op != Op::kDo) return "WHILE without DO";
            do_of[k] = stk.back();
            stk.pop();
            p[k].jip = at[do_of[k]] - at[k];
        }
    }
    if (!stk.empty()) return "unterminated IF or DO";
    // BREAK / CONT / ENDIF targets (brw_set_uip_jip).
    for (uint32_t k = 0; k < n; ++k) {
        Inst& i = p[k];
        if (i.op == Op::kHalt) return "HALT is not supported";
        if (i.op != Op::kBreak && i.op != Op::kCont && i.op != Op::kEndif) continue;
        const int32_t end = next_block_end(p, at, k, do_of);
        if (i.op == Op::kEndif) {
            i.jip = end < 0 ? kInstBytes : end - at[k];
        } else {
            uint32_t w = k + 1;
            for (; w < n; ++w)
                if (p[w].op == Op::kWhile && do_of[w] <= k) break;
            if (w >= n || end < 0) return "BREAK/CONT outside a loop";
            i.jip = end - at[k];
            i.uip = at[w] - at[k];
        }
    }
    out.clear();
    if (!out.reserve(static_cast<size_t>(pos) / 4)) return "out of memory";
    for (uint32_t k = 0; k < n; ++k) {
        if (p[k].op == Op::kDo) continue;
        uint64_t q[2];
        const char* err = nullptr;
        if (!encode(p[k], q, &err)) return err ? err : "encoding failed";
        for (uint64_t w : q) {
            out.push(abi::cpu_to_le32(static_cast<uint32_t>(w)));
            out.push(abi::cpu_to_le32(static_cast<uint32_t>(w >> 32)));
        }
    }
    return out.failed() ? "out of memory" : nullptr;
}

} // namespace fb::xe::eu
