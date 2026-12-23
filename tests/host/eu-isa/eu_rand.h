// Random instructions for every opcode of a generation, shared by the encoder tests
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <cstdint>
#include <random>
#include "drivers/intel-xe/eu/gen.h"
namespace eu = fb::xe::eu;
using eu::Op;
using eu::Type;
using eu::File;
using eu::Fmt;

static std::mt19937 rng(12345);
static uint32_t rnd(uint32_t n) { return rng() % n; }
static bool coin(uint32_t n = 2) { return rnd(n) == 0; }

static const Type kRegTypes[] = {Type::kUB, Type::kB, Type::kUW, Type::kW, Type::kUD, Type::kD, Type::kHF, Type::kF,
                                 Type::kUQ, Type::kQ, Type::kDF, Type::kBF};
static const Type kImmTypes[] = {Type::kUW, Type::kW, Type::kUD, Type::kD, Type::kHF, Type::kF, Type::kUV, Type::kV,
                                 Type::kVF, Type::kUQ, Type::kQ, Type::kDF};
template <size_t N> static Type pick(const Type (&t)[N], const eu::Gen& g) {
    for (;;) {
        const Type x = t[rnd(N)];
        if (g.has(x)) return x;
    }
}
static uint8_t stride(uint32_t max) { // 0, 1, 2, ... max
    const uint32_t k = rnd(__builtin_ctz(max) + 2);
    return k ? uint8_t(1u << (k - 1)) : 0;
}

static const uint8_t kArfs[] = {eu::kArfNull, eu::kArfAddr, eu::kArfAcc, eu::kArfFlag, eu::kArfMask, eu::kArfState,
                                eu::kArfControl, eu::kArfIp, eu::kArfTimestamp};

static eu::Reg rnd_reg(const eu::Gen& g, bool dst, bool align16, uint32_t src = 0) {
    eu::Reg r;
    r.file = coin(6) ? File::kArf : File::kGrf;
    r.type = pick(kRegTypes, g);
    if (r.file == File::kArf) {
        do r.nr = kArfs[rnd(sizeof kArfs)] + (coin() ? 0 : rnd(2));
        while (!dst && src == 1 && (r.nr == eu::kArfAcc || r.nr == eu::kArfAcc + 1));
    } else {
        r.nr = uint8_t(rnd(g.grfs));
    }
    const uint32_t sz = eu::type_size(r.type);
    r.subnr = uint8_t(rnd(g.grf_bytes / sz) * sz);
    if (align16) {
        r.subnr = coin() ? 16 : 0, r.vstride = coin() ? 4 : 0, r.swizzle = uint8_t(rnd(256)), r.mask = uint8_t(1 + rnd(15));
        r.hstride = 1;
    } else if (dst) {
        r.hstride = uint8_t(1u << rnd(3));
        if (r.is_null() && sz == 1 && r.hstride == 1) r.hstride = 2;
    } else {
        r.vstride = stride(32), r.width = uint8_t(1u << rnd(5)), r.hstride = stride(4);
        if (g.verx10 >= 200 && src == 1 && (r.subnr & 1)) r.subnr &= ~1; // src1 cannot name odd bytes
    }
    if (!dst) r.neg = coin(), r.abs = coin();
    const bool src1_ok = g.verx10 >= 120;
    if (coin(5) && (src != 1 || src1_ok)) {
        const int lim = g.verx10 >= 200 ? 1024 : 512;
        r.file = File::kGrf, r.indirect = true, r.addr_subnr = uint8_t(rnd(16)), r.nr = r.subnr = 0;
        r.addr_imm = int16_t(int(rnd(2 * lim)) - lim);
        if (align16) r.addr_imm &= ~15;
        if (g.verx10 >= 200 && src == 1) r.addr_imm &= ~1;
        if (!dst && !align16 && coin(3)) r.vstride = eu::kVxH;
    }
    return r;
}

static eu::Swsb rnd_swsb(const eu::Gen& g, Op op) {
    eu::Swsb s;
    if (g.swsb == eu::SwsbModel::kNone) return s;
    const bool xe2 = g.swsb == eu::SwsbModel::kXe2, unordered = eu::is_send(op) || op == Op::kMath || op == Op::kDpas;
    switch (rnd(4)) {
    case 0: return s;
    case 1:
        s.regdist = 1 + rnd(7);
        if (g.swsb != eu::SwsbModel::kGfx12) {
            const eu::Pipe p[] = {eu::kPipeNone, eu::kPipeAll, eu::kPipeFloat, eu::kPipeInt, eu::kPipeLong, eu::kPipeMath,
                                  eu::kPipeScalar};
            s.pipe = p[rnd(xe2 ? 7 : 5)];
        }
        return s;
    case 2:
        s.sbid = rnd(xe2 ? 32 : 16), s.mode = uint8_t(1u << rnd(3));
        return s;
    default:
        s.regdist = 1 + rnd(7), s.sbid = rnd(xe2 ? 32 : 16);
        if (xe2) {
            if (op == Op::kDpas) s.mode = uint8_t(1u << rnd(3));
            else if (eu::is_send(op)) s.mode = eu::kSbidSet, s.pipe = coin(3) ? eu::kPipeInt : coin() ? eu::kPipeFloat : eu::kPipeAll;
            else if (coin(3)) s.mode = eu::kSbidDst, s.pipe = eu::kPipeAll;
            else s.mode = coin() ? eu::kSbidDst : eu::kSbidSrc;
        } else {
            s.mode = unordered ? eu::kSbidSet : eu::kSbidDst;
        }
        return s;
    }
}

static eu::Inst rnd_inst(const eu::Gen& g, Op op) {
    eu::Inst i;
    const Fmt f = g.fmt(op);
    i.op = op;
    if (f == Fmt::kPlain) return i;
    i.exec = uint8_t(1u << rnd(6));
    i.group = uint8_t(rnd(32 / g.group_unit) * g.group_unit);
    i.pred = uint8_t(rnd(g.verx10 >= 200 ? 4 : 14)), i.pred_inv = coin();
    i.flag = uint8_t(rnd(g.verx10 >= 200 ? 8 : 4)), i.nomask = coin(), i.debug = coin();
    i.swsb = rnd_swsb(g, op);
    if (g.verx10 >= 120) i.atomic = coin();
    else i.dd_clear = coin(), i.dd_check = coin(), i.thread_ctrl = uint8_t(rnd(3));
    const bool acc = g.verx10 < 200;
    switch (f) {
    case Fmt::kOne: case Fmt::kTwo: {
        i.sat = coin(), i.acc_wr = acc && coin();
        if (op == Op::kSync) {
            const uint8_t fn[] = {0, 2, 3, 13, 14, 15};
            i.cmod = fn[rnd(6)];
            if (coin()) i.src[0] = eu::imm_ud(rng());
            return i;
        }
        i.align16 = g.align16 && op != Op::kWait && coin();
        i.cmod = uint8_t(op == Op::kMath ? 1 + rnd(15) : rnd(10));
        i.dst = rnd_reg(g, true, i.align16);
        i.src[0] = rnd_reg(g, false, i.align16);
        eu::Reg im;
        im.file = File::kImm, im.type = pick(kImmTypes, g), im.imm = uint64_t(rng()) << 32 | rng();
        if (eu::type_size(im.type) < 8) im.imm &= 0xffffffff;
        if (f == Fmt::kOne && coin(3) && op != Op::kWait) {
            i.src[0] = im;
            if (g.verx10 >= 120 && eu::type_size(im.type) == 8) i.cmod = 0;
        }
        if (f == Fmt::kTwo) {
            i.src[1] = rnd_reg(g, false, i.align16, 1);
            if (coin(3) && eu::type_size(im.type) < 8) i.src[1] = im;
        }
        return i;
    }
    case Fmt::kThree: case Fmt::kDpas: {
        i.sat = op != Op::kBfn && coin(), i.acc_wr = acc && coin();
        i.cmod = uint8_t(rnd(10));
        if (op == Op::kBfn) {
            const uint8_t c[] = {0, eu::kCmZ, eu::kCmG, eu::kCmL};
            i.cmod = c[rnd(4)], i.bfn = uint8_t(rnd(256));
        }
        if (g.align16) {
            i.align16 = true;
            const Type t[] = {Type::kF, Type::kD, Type::kUD, Type::kDF, Type::kHF};
            i.dst = rnd_reg(g, true, true), i.dst.file = File::kGrf, i.dst.indirect = false, i.dst.addr_imm = 0;
            i.dst.nr = rnd(128), i.dst.subnr = uint8_t(4 * rnd(8)), i.dst.type = t[rnd(5)];
            const Type st = t[rnd(5)];
            for (int s = 0; s < 3; ++s) {
                eu::Reg& r = i.src[s];
                r.file = File::kGrf, r.type = st, r.nr = rnd(128), r.subnr = uint8_t(2 * rnd(16)), r.vstride = 4;
                r.neg = coin(), r.abs = coin(), r.rep = coin(), r.swizzle = uint8_t(rnd(256));
            }
            return i;
        }
        const bool fl = coin();
        auto ty = [&] {
            for (;;) {
                const Type t = pick(kRegTypes, g);
                if (eu::type_is_float(t) == fl && (g.verx10 >= 120 || eu::type_size(t) < 8)) return t;
            }
        };
        i.dst.file = coin(8) ? File::kArf : File::kGrf, i.dst.nr = i.dst.is_grf() ? rnd(128) : coin() ? 0 : 0x20;
        i.dst.type = ty(), i.dst.hstride = coin() ? 1 : 2;
        const uint32_t align = g.verx10 >= 200 ? 2 : 1;
        i.dst.subnr = g.verx10 == 110 ? 0 : uint8_t(rnd(g.grf_bytes / align) * align);
        const uint8_t vs[] = {0, uint8_t(g.verx10 >= 120 ? 1 : 2), 4, 8};
        for (int s = 0; s < 3; ++s) {
            eu::Reg& r = i.src[s];
            r.file = coin(8) && (g.verx10 >= 120 || s == 1) ? File::kArf : File::kGrf;
            r.nr = r.is_grf() ? rnd(128) : 0x20, r.type = ty(), r.subnr = uint8_t(rnd(g.grf_bytes / align) * align);
            r.vstride = s == 2 ? 0 : vs[rnd(4)], r.hstride = stride(4), r.width = 1;
            if (op != Op::kBfn) r.neg = coin(), r.abs = coin();
            if (s != 1 && coin(4) && f != Fmt::kDpas && (s == 0 || g.verx10 >= 120 || !i.src[0].is_imm())) {
                r = eu::Reg{};
                r.file = File::kImm, r.type = fl ? Type::kHF : coin() ? Type::kW : Type::kUW, r.imm = rnd(65536) * 0x10001u;
            }
        }
        if (f == Fmt::kDpas) {
            const uint8_t sd[] = {1, 2, 4, 8, 16};
            i.sdepth = sd[1 + rnd(4)], i.rcount = uint8_t(1 + rnd(8)), i.sub1 = rnd(4), i.sub2 = rnd(4);
            i.dst.hstride = 1;
            for (int s = 0; s < 3; ++s) i.src[s].neg = i.src[s].abs = false;
        }
        return i;
    }
    case Fmt::kSend: case Fmt::kSplitSend: {
        i.thread_ctrl = 0;
        i.dst = coin(4) ? eu::null_reg() : eu::grf(rnd(128), Type::kUD);
        i.src[0] = eu::grf(rnd(128), Type::kUD);
        i.sfid = rnd(16), i.eot = coin();
        if (f == Fmt::kSend) {
            i.acc_wr = false;
            i.desc_reg = coin(4);
            i.desc = i.desc_reg ? 0 : rng() & 0x7fffffff;
            return i;
        }
        i.src[1] = coin(4) ? eu::null_reg() : eu::grf(rnd(128), Type::kUD);
        i.desc_reg = coin(3), i.ex_desc_reg = coin(3);
        i.desc = i.desc_reg ? 0 : g.verx10 >= 120 ? rng() : rng() & 0x7fffffff;
        const bool ugm = g.verx10 >= 200 && i.sfid == 15;
        if (i.ex_desc_reg) {
            i.ex_desc_sub = uint8_t(4 * rnd(8));
            if (g.verx10 >= 120 && coin()) i.ex_bso = !ugm;
            if (i.ex_bso || ugm) i.src1_len = rnd(32);
            if (ugm) i.ex_extra = rng() & 0xfff8f000 & ~0x00070000u;
            if (ugm) i.ex_bso = false;
        } else {
            i.ex_desc = g.verx10 >= 120 ? rng() & ~0x3fu : rng() & 0xffff03c0;
            if (g.verx10 >= 120 && !ugm) i.ex_bso = coin(4);
        }
        if (g.verx10 < 120) i.dst.subnr = coin() ? 16 : 0, i.src[0].subnr = coin() ? 16 : 0;
        if (g.verx10 >= 120 && g.verx10 < 200) i.fusion = coin();
        return i;
    }
    case Fmt::kBranch1: case Fmt::kBranch2: {
        if (op != Op::kJoin) i.branch_ctrl = coin();
        const uint32_t unit = 16;
        if (op == Op::kJmpi) i.exec = 1;
        i.jip = (int32_t(rnd(1 << 20)) - (1 << 19)) * int32_t(unit);
        if (f == Fmt::kBranch2) i.uip = (int32_t(rnd(1 << 20)) - (1 << 19)) * int32_t(unit);
        const bool reg = op == Op::kRet || ((op == Op::kJmpi || op == Op::kBrd || op == Op::kBrc || op == Op::kCall ||
                                             op == Op::kCalla) && coin(3));
        if (op == Op::kCall || op == Op::kCalla) i.dst = eu::grf(rnd(128), Type::kUD, 4 * rnd(8)), i.dst.vstride = 0, i.dst.width = 1;
        if (reg) {
            i.jip = i.uip = 0;
            i.src[0] = eu::region(eu::grf(rnd(128), coin() ? Type::kUD : Type::kD, 4 * rnd(8)), 2, 2, 1);
        }
        return i;
    }
    default: return i;
    }
}

