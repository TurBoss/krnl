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

// Long ALU forms that may write o[] instead of a register (Mesa nv50 setDst with FILE_SHADER_OUTPUT)
bool out_capable(Insn b) {
    const uint32_t l = lo(b), h = hi(b);
    if ((l & 3) != 1 || (h & 3) != 0 || (h & 0x48) || g80::predicated(b)) return false;
    switch (l >> 28) {
    case 0x1: return b == g80::mov(0, 0) || (b & ~(Insn{0x7f} << 9)) == g80::ld_a(0, 0);
    case 0x2: case 0x3: case 0xa: case 0xe: return true;
    case 0xb: return (h & 0xe0000000u) != 0xc0000000u; // not preop
    case 0xc: return !(h & 0x80000000u);               // not quadop
    case 0xd: return (h & 0xe0000000u) == 0;            // logic
    default: return false;
    }
}

// Long forms whose only effect is the register result: moves, loads, interpolation and ALU ops
bool pure(Insn b) {
    const uint32_t l = lo(b), h = hi(b);
    if ((l & 3) != 1 || (h & 3) == 1 || (h & 3) == 2 || (h & 0x48)) return false;
    switch (l >> 28) {
    case 0x1: case 0x2: case 0x3: case 0x6: case 0x8: case 0x9: case 0xa: case 0xb: case 0xc: case 0xe: return true;
    case 0xd: return (h & 0xe0000000u) == 0 || (h & 0xe0000000u) == 0x40000000u; // logic, ld l[]
    default: return false;
    }
}

// o[] word of "st b32 o[word] $r" (the value in the C slot), or -1
int st_o_word(const LInst& in) {
    if (in.kind != Kind::kNormal || (in.bits & ~(Insn{0x3fff} << 9)) != g80::st_o(0, 0)) return -1;
    return static_cast<int>((lo(in.bits) >> 9) & 0x3fff);
}

// Rewrites pairs (x = code[i - 1], y = code[i]) in one block where x writes the register y reads in the slots of
// ys_mask (and no other) and that register is dead after y: apply(x, y) folds y into x
template <class Match, class Apply> const char* fuse_pairs(Lir& L, unsigned ys_mask, Match match, Apply apply) {
    const unsigned ys = static_cast<unsigned>(__builtin_ctz(ys_mask));
    Live lv;
    if (const char* e = liveness(L, lv)) return e;
    Vec<uint32_t> live;
    Vec<uint8_t> fuse;
    if (!live.resize(lv.words) || !fuse.resize(L.code.size())) return "out of memory";
    for (uint8_t& f : fuse) f = 0;
    bool any = false;
    for (size_t b = 0; b < lv.nb; ++b) {
        for (size_t w = 0; w < lv.words; ++w) live[w] = lv.lout[b * lv.words + w];
        for (uint32_t i = lv.bstart[b + 1]; i-- > lv.bstart[b];) {
            const LInst& y = L.code[i];
            if (i > lv.bstart[b] && y.kind == Kind::kNormal) {
                const LInst& x = L.code[i - 1];
                const Ref d = x.slot[0], r = y.slot[ys];
                if (x.kind == Kind::kNormal && x.defs == 1 && !x.partial && d.v != kNoV && d.v == r.v && !d.sub && !d.half &&
                    !r.sub && !r.half && !((live[d.v / 32] >> (d.v % 32)) & 1) && L.vregs[d.v].fixed < 0 && match(x, y)) {
                    bool other = false; // y reads the register only in that slot
                    for (unsigned k = 0; k < kSlots; ++k)
                        other |= ((ys_mask >> k) & 1) ? y.slot[k].v != r.v || y.slot[k].sub || y.slot[k].half
                                                      : y.slot[k].v == d.v;
                    if (!other) fuse[i] = 1, any = true;
                }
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
            apply(x, L.code[i]);
            continue;
        }
        L.code[w++] = L.code[i];
    }
    return L.code.resize(w) ? nullptr : "out of memory";
}

} // namespace

// Definitions dead after their instruction go, repeated for the inputs of the removed ones (zero initialized
// temps overwritten before any read, unused results)
const char* drop_dead(Lir& L) {
    Vec<uint32_t> live;
    Vec<uint8_t> dead;
    for (bool any = true; any;) {
        any = false;
        Live lv;
        if (const char* e = liveness(L, lv)) return e;
        if (!live.resize(lv.words) || !dead.resize(L.code.size())) return "out of memory";
        for (size_t b = 0; b < lv.nb; ++b) {
            for (size_t w = 0; w < lv.words; ++w) live[w] = lv.lout[b * lv.words + w];
            for (uint32_t i = lv.bstart[b + 1]; i-- > lv.bstart[b];) {
                const LInst& in = L.code[i];
                const uint32_t d = in.slot[0].v;
                dead[i] = in.kind == Kind::kNormal && in.defs == 1 && d != kNoV && L.vregs[d].fixed < 0 &&
                          !((live[d / 32] >> (d % 32)) & 1) && pure(in.bits);
                if (dead[i]) {
                    any = true;
                    continue;
                }
                for_defs(in, [&](uint32_t v) {
                    if (!in.partial && !in.predicated()) live[v / 32] &= ~(1u << (v % 32));
                });
                for_uses(L, in, [&](uint32_t v) { live[v / 32] |= 1u << (v % 32); });
            }
        }
        if (!any) break;
        size_t w = 0;
        for (size_t i = 0; i < L.code.size(); ++i)
            if (!dead[i]) L.code[w++] = L.code[i];
        if (!L.code.resize(w)) return "out of memory";
    }
    return nullptr;
}

// "set $r cc a b; set $c # ne u32 $r 0" with $r dead after the test becomes "set $c # cc a b": the set results
// are 0 / ~0, so the flags of either agree (Mesa nv50 emits the compare into $c directly)
const char* fuse_conditions(Lir& L) {
    // "set $r cc a b; not $s $r" becomes "set $s !cc a b" (floats: the unordered results flip as well)
    const char* e = fuse_pairs(
        L, 6, [](const LInst& x, const LInst& y) { return is_set(x.bits) && y.bits == g80::inot(0, 0); },
        [](LInst& x, const LInst& y) {
            x.bits ^= Insn{(lo(x.bits) >> 28) == 0x3 ? 0x7u : 0xfu} << 46;
            x.slot[0] = y.slot[0];
        });
    if (e) return e;
    return fuse_pairs(
        L, 2, [](const LInst& x, const LInst& y) { return ne0_test(y.bits) >= 0 && is_set(x.bits); },
        [](LInst& x, const LInst& y) {
            x.bits = g80::cwrite(g80::discard_dst(x.bits), static_cast<uint8_t>(ne0_test(y.bits)));
            x.slot[0] = Ref{}, x.defs = 0;
        });
}

// "op $r ...; ...; st b32 o[w] $r" in one block, with $r read only by the store and dead after it, becomes
// "op o[w] ..." when nothing in between writes o[w] (Mesa nv50: add f32 o[0x30] ..., mov b32 o[0x10] a[0x0])
const char* fuse_outputs(Lir& L) {
    Live lv;
    if (const char* e = liveness(L, lv)) return e;
    Vec<uint32_t> live, into, pend; // into[y] = 1 + index of the instruction taking store y over, ~0 for it; pend its word
    if (!live.resize(lv.words) || !into.resize(L.code.size()) || !pend.resize(L.code.size())) return "out of memory";
    for (uint32_t& t : into) t = 0;
    bool any = false;
    auto writes_o = [](const LInst& in, int w) {
        const uint32_t h = hi(in.bits);
        return st_o_word(in) == w || ((lo(in.bits) & 3) == 1 && (h & 3) != 3 && (h & 8) &&
                                      static_cast<int>((lo(in.bits) >> g80::kPosD) & 0x7f) == w);
    };
    for (size_t b = 0; b < lv.nb; ++b) {
        for (size_t w = 0; w < lv.words; ++w) live[w] = lv.lout[b * lv.words + w];
        for (uint32_t i = lv.bstart[b + 1]; i-- > lv.bstart[b];) {
            const LInst& y = L.code[i];
            const int word = st_o_word(y);
            const uint32_t r = y.slot[3].v;
            if (word >= 0 && word < 0x7f && r != kNoV && !y.slot[3].sub && !y.slot[3].half && L.vregs[r].fixed < 0 &&
                L.vregs[r].size == 1 && !((live[r / 32] >> (r % 32)) & 1)) {
                for (uint32_t j = i; j-- > lv.bstart[b];) {
                    const LInst& x = L.code[j];
                    bool reads = false, defs = false;
                    for_uses(L, x, [&](uint32_t v) { reads |= v == r; });
                    for_defs(x, [&](uint32_t v) { defs |= v == r; });
                    if (defs) {
                        if (!reads && x.defs == 1 && x.slot[0].v == r && !x.slot[0].sub && !x.slot[0].half && !x.partial &&
                            !into[j] && out_capable(x.bits))
                            into[i] = j + 1, into[j] = ~0u, pend[j] = uint32_t(word), any = true;
                        break;
                    }
                    if (reads || writes_o(x, word) || (into[j] == ~0u && pend[j] == uint32_t(word))) break;
                }
            }
            for_defs(y, [&](uint32_t v) {
                if (!y.partial && !y.predicated()) live[v / 32] &= ~(1u << (v % 32));
            });
            for_uses(L, y, [&](uint32_t v) { live[v / 32] |= 1u << (v % 32); });
        }
    }
    if (!any) return nullptr;
    for (size_t i = 0; i < L.code.size(); ++i)
        if (into[i] && into[i] != ~0u) {
            LInst& x = L.code[into[i] - 1];
            x.bits |= Insn{8} << 32 | Insn{static_cast<uint32_t>(st_o_word(L.code[i]))} << g80::kPosD;
            x.slot[0] = Ref{}, x.defs = 0;
        }
    size_t w = 0;
    for (size_t i = 0; i < L.code.size(); ++i)
        if (!into[i] || into[i] == ~0u) L.code[w++] = L.code[i];
    return L.code.resize(w) ? nullptr : "out of memory";
}

} // namespace fb::nvt::cg
