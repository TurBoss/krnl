// Intel EU shader compiler: instruction forms of the older generations
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/intel-xe/eu/cg_int.h"

namespace fb::xe::eu::cg {

const char* legalize(Vec<Inst>& prog, const Gen& g) {
    for (Inst& i : prog) {
        if (g.verx10 < 80 && i.op == Op::kCmp && i.dst.is_null()) i.thread_ctrl = kThreadSwitch;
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
