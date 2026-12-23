// Intel EU shader compiler: instruction forms of the older generations
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/intel-xe/eu/cg_int.h"

namespace fb::xe::eu::cg {

// Align16 access mode has no SIMD16 before Gfx7.5 and takes four doubles at most. The halves run in the order the halves of
// a compressed instruction do.
static const char* split_3src(Vec<Inst>& prog, const Gen& g) {
    Vec<Inst> out;
    for (Inst i : prog) {
        const bool wide = is_3src(i.op) && (type_size(i.dst.type) == 8 ? i.exec == 8 : i.exec == 16 && g.verx10 < 75);
        if (wide) i.exec /= 2;
        out.push(i);
        if (!wide) continue;
        i.group = static_cast<uint8_t>(i.group + i.exec), ++i.dst.nr;
        for (Reg& r : i.src)
            if (r.hstride || r.vstride) ++r.nr;
        out.push(i);
    }
    if (out.failed()) return "out of memory";
    prog = static_cast<Vec<Inst>&&>(out);
    return nullptr;
}

// Channel 8 on of an operand
static Reg upper_half(Reg r) {
    if (!r.is_grf() || (!r.vstride && !r.hstride)) return r;
    const uint32_t w = r.width ? r.width : 1;
    return offset(r, (8 / w * r.vstride + 8 % w * r.hstride) * type_size(r.type));
}

// The two SIMD8 halves of a SIMD16 instruction, in the order of a compressed one
static void push_halves(Vec<Inst>& out, Inst i) {
    i.exec = 8;
    out.push(i);
    i.group = static_cast<uint8_t>(i.group + 8);
    i.dst = offset(i.dst, 8u * i.dst.hstride * type_size(i.dst.type));
    for (Reg& r : i.src) r = upper_half(r);
    out.push(i);
}

// WaCMPInstFlagDepClearedEarly of Ivy Bridge (Mesa elk_fs.cpp:4515): a CMP that writes a GRF clears the flag dependency
// early in SIMD16, so it runs as two halves. To the null register, it needs a dword type (elk_fs_generator.cpp:1716).
static const char* split_cmp7(Vec<Inst>& prog) {
    Vec<Inst> out;
    for (Inst i : prog) {
        const bool cmp = (i.op == Op::kCmp || i.op == Op::kCmpn) && i.exec == 16;
        if (cmp && i.dst.is_null()) i.dst.type = Type::kD;
        if (!cmp || i.dst.is_null()) {
            out.push(i);
            continue;
        }
        if (i.dst.indirect || i.src[0].indirect || i.src[1].indirect) return "indirect operands of a SIMD16 CMP";
        push_halves(out, i);
    }
    if (out.failed()) return "out of memory";
    prog = static_cast<Vec<Inst>&&>(out);
    return nullptr;
}

// Mixed HF/F float mode has no SIMD16 to a packed f16 destination, before Gfx11 also none to f32 and no indirect sources
// (SKL/CHV vol 7, ICL vol 9 p.405 "Mixed Mode Float Operations"; the BDW table lists none, elk applies them to BDW)
static const char* split_mixed(Vec<Inst>& prog, const Gen& g) {
    Vec<Inst> out;
    for (const Inst& i : prog) {
        const uint32_t n = g.fmt(i.op) == Fmt::kOne ? 1 : g.fmt(i.op) == Fmt::kTwo ? 2 : 0;
        bool hf = i.dst.type == Type::kHF, f = i.dst.type == Type::kF;
        for (uint32_t k = 0; k < n; ++k) hf |= i.src[k].type == Type::kHF, f |= i.src[k].type == Type::kF;
        const bool old = g.verx10 < 110;
        const bool wide = n && hf && f && i.exec == 16 && ((old && i.dst.type == Type::kF) || (i.dst.type == Type::kHF && i.dst.hstride == 1));
        if (!wide) {
            out.push(i);
            continue;
        }
        if (old && (i.dst.indirect || i.src[0].indirect || i.src[1].indirect)) return "indirect operands in mixed float mode";
        push_halves(out, i);
    }
    if (out.failed()) return "out of memory";
    prog = static_cast<Vec<Inst>&&>(out);
    return nullptr;
}

const char* legalize(Vec<Inst>& prog, const Gen& g) {
    if (!g.align1_3src)
        if (const char* e = split_3src(prog, g)) return e;
    if (g.verx10 == 70)
        if (const char* e = split_cmp7(prog)) return e;
    if (g.verx10 >= 80 && g.verx10 < 120)
        if (const char* e = split_mixed(prog, g)) return e;
    for (Inst& i : prog) {
        if (g.verx10 >= 70 && g.verx10 < 80 && i.op == Op::kCmp && i.dst.is_null()) i.thread_ctrl = kThreadSwitch;
        if (g.align1_3src || !is_3src(i.op)) continue;
        // align16 sources: rows of four dwords with a swizzle, or one dword for all channels; registers of doubles
        i.align16 = true;
        const uint32_t size = type_size(i.dst.type);
        if (i.dst.subnr % 16 || i.dst.hstride != 1 || size < 4) return "3-source destination is not a row of dwords";
        for (Reg& r : i.src) {
            if (!r.is_grf() || type_size(r.type) != size) return "3-source operand is not a register of dwords";
            if (size == 8) {
                if (r.hstride != 1 || r.vstride != r.width || r.subnr) return "3-source region has no align16 form";
                continue;
            }
            if (!r.hstride && !r.vstride) {
                r.rep = true;
            } else if (!r.hstride && r.vstride == 4 && r.width == 4) { // component of each vec4
                r.swizzle = static_cast<uint8_t>(r.subnr % 16 / 4 * 0x55), r.subnr &= 16;
            } else if (r.hstride != 1 || r.vstride != r.width || r.subnr % 16) {
                return "3-source region has no align16 form";
            }
        }
    }
    return nullptr;
}

} // namespace fb::xe::eu::cg
