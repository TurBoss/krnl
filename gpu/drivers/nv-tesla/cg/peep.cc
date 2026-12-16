// G80 LIR peephole passes between instruction selection and register allocation
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/nv-tesla/cg/lir.h"

namespace fb::nvt::cg {
namespace {

using g80::hi;
using g80::lo;

bool is_set(Insn b) { // iset / fset with a register result, no immediate, no $c write
    const uint32_t l = lo(b), h = hi(b);
    return ((l & 0xf0000003u) == 0x30000001u || (l & 0xf0000003u) == 0xb0000001u) && (h & 0xe0000000u) == 0x60000000u &&
           (h & 3) == 0 && !(h & 0x40) && !g80::predicated(b);
}

// $c<c> = (r != 0) as emitted for branch, kill and select conditions
int ne0_test(Insn b) {
    for (uint8_t c = 0; c < 4; ++c)
        if (b == g80::cwrite(g80::discard_dst(g80::iset(0, g80::kNe, 0, g80::R(g80::kRZ), false)), c)) return c;
    return -1;
}

} // namespace

// "set $r cc a b; set $c # ne u32 $r 0" with $r dead after the test becomes "set $c # cc a b": the set results
// are 0 / ~0, so the flags of either agree (Mesa nv50 emits the compare into $c directly)
const char* fuse_conditions(Lir& L) {
    Live lv;
    if (const char* e = liveness(L, lv)) return e;
    Vec<uint32_t> live;
    Vec<uint8_t> fuse; // per test instruction: the set before it writes the $c register
    if (!live.resize(lv.words) || !fuse.resize(L.code.size())) return "out of memory";
    for (uint8_t& f : fuse) f = 0;
    bool any = false;
    for (size_t b = 0; b < lv.nb; ++b) {
        for (size_t w = 0; w < lv.words; ++w) live[w] = lv.lout[b * lv.words + w];
        for (uint32_t i = lv.bstart[b + 1]; i-- > lv.bstart[b];) {
            const LInst& y = L.code[i];
            if (i > lv.bstart[b] && y.kind == Kind::kNormal && ne0_test(y.bits) >= 0) {
                const LInst& x = L.code[i - 1];
                const Ref d = x.slot[0], r = y.slot[1];
                if (x.kind == Kind::kNormal && is_set(x.bits) && x.defs == 1 && !x.partial && d.v != kNoV && d.v == r.v &&
                    !d.sub && !d.half && !r.sub && !r.half && !((live[d.v / 32] >> (d.v % 32)) & 1) && L.vregs[d.v].fixed < 0)
                    fuse[i] = 1, any = true;
            }
            for_defs(y, [&](uint32_t v) {
                if (!y.partial && !y.predicated()) live[v / 32] &= ~(1u << (v % 32));
            });
            for_uses(L, y, [&](uint32_t v) { live[v / 32] |= 1u << (v % 32); });
        }
    }
    if (!any) return nullptr;
    size_t w = 0;
    for (size_t i = 0; i < L.code.size(); ++i) {
        if (fuse[i]) {
            LInst& x = L.code[w - 1];
            x.bits = g80::cwrite(g80::discard_dst(x.bits), static_cast<uint8_t>(ne0_test(L.code[i].bits)));
            x.slot[0] = Ref{}, x.defs = 0;
            continue;
        }
        L.code[w++] = L.code[i];
    }
    return L.code.resize(w) ? nullptr : "out of memory";
}

} // namespace fb::nvt::cg
