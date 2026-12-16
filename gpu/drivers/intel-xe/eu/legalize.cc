// Intel EU shader compiler: instruction forms of the older generations
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/intel-xe/eu/cg_int.h"

namespace fb::xe::eu::cg {

// The halves run in the order the halves of a compressed instruction do
static const char* split_3src(Vec<Inst>& prog) {
    Vec<Inst> out;
    for (Inst i : prog) {
        const bool wide = is_3src(i.op) && i.exec == 16;
        if (wide) i.exec = 8;
        out.push(i);
        if (!wide) continue;
        i.group = static_cast<uint8_t>(i.group + 8), ++i.dst.nr;
        for (Reg& r : i.src)
            if (r.hstride || r.vstride) ++r.nr;
        out.push(i);
    }
    if (out.failed()) return "out of memory";
    prog = static_cast<Vec<Inst>&&>(out);
    return nullptr;
}

const char* legalize(Vec<Inst>& prog, const Gen& g) {
    if (g.align16 && g.verx10 < 75) // no SIMD16 in align16 access mode
        if (const char* e = split_3src(prog)) return e;
    for (Inst& i : prog) {
        if (g.verx10 >= 70 && g.verx10 < 80 && i.op == Op::kCmp && i.dst.is_null()) i.thread_ctrl = kThreadSwitch;
        if (g.align1_3src || !is_3src(i.op)) continue;
        // align16 sources: rows of four dwords with a swizzle, or one dword for all channels
        i.align16 = true;
        if (i.dst.subnr % 16 || i.dst.hstride != 1 || type_size(i.dst.type) != 4) return "3-source destination is not a row of dwords";
        for (Reg& r : i.src) {
            if (!r.is_grf() || type_size(r.type) != 4) return "3-source operand is not a register of dwords";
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
