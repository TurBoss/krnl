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

// "st b32 l[off] $r" without predicate or address register: off, else -1
int64_t st_l_off(const LInst& in) {
    if (in.kind != Kind::kNormal || (in.bits & ~(Insn{0xffff} << 9)) != g80::st_l(0, 0)) return -1;
    return (lo(in.bits) >> 9) & 0xffff;
}
// "ld b32 $r l[off]" without predicate or address register: off, else -1
int64_t ld_l_off(const LInst& in) {
    if (in.kind != Kind::kNormal || (in.bits & ~(Insn{0xffff} << 9)) != g80::ld_l(0, 0)) return -1;
    return (lo(in.bits) >> 9) & 0xffff;
}
// Any l[] access: its byte range [a, b), the whole space for addressed ones; false for others
bool l_range(const LInst& in, uint32_t& a, uint32_t& b) {
    const uint32_t l = lo(in.bits), h = hi(in.bits);
    if (in.kind != Kind::kNormal || (l & 0xf0000003u) != 0xd0000001u || ((h >> 29) != 2 && (h >> 29) != 3)) return false;
    const uint32_t sz = (h >> 21) & 7, n = sz == 5 ? 16 : sz == 4 ? 8 : 4;
    if ((l & 0x0c000000u) || (h & 4)) a = 0, b = ~0u; // $a relative
    else a = (l >> 9) & 0xffff, b = a + n;
    return true;
}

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

// Stores of 4 (2) words to l[16k] (l[8k]) in one block become one b128 (b64) store of a register tuple at the last
// of them (Mesa nv50 MemoryOpt combineSt): values with one def and one use are computed into the tuple, others copied
const char* vector_stores(Lir& L) {
    Live lv;
    if (const char* e = liveness(L, lv)) return e;
    const size_t nv = L.vregs.size(), n = L.code.size();
    Vec<uint32_t> ndef, nuse, defat;
    if (!ndef.resize(nv) || !nuse.resize(nv) || !defat.resize(nv)) return "out of memory";
    for (size_t v = 0; v < nv; ++v) ndef[v] = nuse[v] = 0;
    for (size_t i = 0; i < n; ++i) {
        const LInst& in = L.code[i];
        for_defs(in, [&](uint32_t v) { ++ndef[v], defat[v] = static_cast<uint32_t>(i); });
        for (unsigned k = 0; k < kSlots; ++k)
            if (in.slot[k].v != kNoV && !((in.defs >> k) & 1)) ++nuse[in.slot[k].v];
        for (uint32_t k = 0; k < in.imp_n; ++k) ++nuse[L.imp[in.imp_off + k]];
    }
    struct Group {
        uint32_t member[4], base;
        uint8_t words, into; // into: bit per member whose value def writes the tuple
    };
    Vec<uint8_t> act; // 0 kept, 1 merged away, 2 the last member: the group's store goes here
    Vec<uint32_t> gidx;
    Vec<Group> grp;
    if (!act.resize(n) || !gidx.resize(n)) return "out of memory";
    for (uint8_t& a : act) a = 0;
    for (size_t b = 0; b < lv.nb; ++b) {
        const uint32_t end = lv.bstart[b + 1];
        for (uint32_t i = lv.bstart[b]; i < end; ++i) {
            const int64_t off = st_l_off(L.code[i]);
            if (off < 0 || act[i]) continue;
            for (uint8_t words = 4; words >= 2; words = static_cast<uint8_t>(words / 2)) {
                const uint32_t base = static_cast<uint32_t>(off) & ~(4u * words - 1);
                uint32_t mem[4] = {}, last = i;
                uint8_t have = 0;
                for (uint32_t j = i; j < end && have != (1u << words) - 1; ++j) {
                    uint32_t a0, a1;
                    if (!l_range(L.code[j], a0, a1) || a1 <= base || a0 >= base + 4 * words) continue;
                    const int64_t o = st_l_off(L.code[j]);
                    if (o < 0 || act[j]) break;
                    const uint32_t w = static_cast<uint32_t>(o - base) / 4;
                    const Ref r = L.code[j].slot[0];
                    if (((have >> w) & 1) || r.v == kNoV || L.vregs[r.v].size != 1 || r.sub || r.half) break;
                    mem[w] = j, last = j, have |= static_cast<uint8_t>(1u << w);
                }
                if (have != (1u << words) - 1) continue;
                uint8_t into = 0, copies = 0;
                bool ok = true;
                for (uint8_t k = 0; k < words && ok; ++k) {
                    const uint32_t v = L.code[mem[k]].slot[0].v, d = defat[v];
                    const LInst& x = L.code[d];
                    if (ndef[v] == 1 && nuse[v] == 1 && d >= lv.bstart[b] && d < mem[k] && x.kind == Kind::kNormal && x.defs == 1 &&
                        x.slot[0].v == v && !x.partial && !x.predicated() && L.vregs[v].fixed < 0) {
                        into |= static_cast<uint8_t>(1u << k);
                        continue;
                    }
                    ++copies; // the copy at the last member reads the value: no redefinition up to there
                    for (uint32_t j = mem[k] + 1; j < last && ok; ++j) for_defs(L.code[j], [&](uint32_t u) { ok &= u != v; });
                }
                if (!ok || copies + 1 >= words) continue;
                Group g{{}, base, words, into};
                for (uint8_t k = 0; k < words; ++k) g.member[k] = mem[k], act[mem[k]] = 1;
                act[last] = 2, gidx[last] = static_cast<uint32_t>(grp.size());
                if (!grp.push(g)) return "out of memory";
                break;
            }
        }
    }
    if (grp.empty()) return nullptr;
    const uint32_t first_tuple = static_cast<uint32_t>(L.vregs.size());
    Vec<uint32_t> tuple;
    if (!tuple.resize(grp.size())) return "out of memory";
    for (size_t gi = 0; gi < grp.size(); ++gi) {
        const Group& g = grp[gi];
        tuple[gi] = L.vreg(g.words);
        for (uint8_t k = 0; k < g.words; ++k)
            if ((g.into >> k) & 1) {
                LInst& x = L.code[defat[L.code[g.member[k]].slot[0].v]];
                x.slot[0] = Ref{tuple[gi], k, 0}, x.partial = true;
            }
    }
    Vec<LInst> out;
    for (size_t i = 0; i < n; ++i) {
        if (act[i] == 1) continue;
        if (act[i] == 0) {
            if (!out.push(L.code[i])) return "out of memory";
            continue;
        }
        const Group& g = grp[gidx[i]];
        const uint32_t t = tuple[gidx[i]];
        for (uint8_t k = 0; k < g.words; ++k) {
            if ((g.into >> k) & 1) continue;
            LInst mv;
            mv.bits = g80::mov(0, 0), mv.defs = 1, mv.partial = true;
            mv.slot[0] = Ref{t, k, 0}, mv.slot[1] = L.code[g.member[k]].slot[0];
            if (!out.push(mv)) return "out of memory";
        }
        LInst st = L.code[i];
        st.bits = (g80::st_l(g.base, 0) & ~(Insn{7} << 53)) | Insn{g.words == 4 ? 5u : 4u} << 53; // b128 / b64
        st.slot[0] = Ref{t, 0, 0};
        if (!out.push(st)) return "out of memory";
    }
    // The first write of each tuple starts its value
    Vec<uint8_t> started;
    if (!started.resize(L.vregs.size() - first_tuple) || L.vregs.failed()) return "out of memory";
    for (uint8_t& x : started) x = 0;
    for (LInst& in : out)
        if ((in.defs & 1) && in.slot[0].v != kNoV && in.slot[0].v >= first_tuple && !started[in.slot[0].v - first_tuple])
            started[in.slot[0].v - first_tuple] = 1, in.partial = false;
    L.code = static_cast<Vec<LInst>&&>(out);
    return nullptr;
}

// Loads of 4 (2) words from l[16k] (l[8k]) in one block become one b128 (b64) load into a register tuple at the first
// of them, the values read as its components (Mesa nv50 MemoryOpt::combineLd)
const char* vector_loads(Lir& L) {
    Live lv;
    if (const char* e = liveness(L, lv)) return e;
    const size_t nv = L.vregs.size(), n = L.code.size();
    Vec<uint32_t> ndef;
    Vec<uint8_t> pinned; // implicit uses name whole vregs
    if (!ndef.resize(nv) || !pinned.resize(nv)) return "out of memory";
    for (size_t v = 0; v < nv; ++v) ndef[v] = 0, pinned[v] = 0;
    for (const LInst& in : L.code) for_defs(in, [&](uint32_t v) { ++ndef[v]; });
    for (const uint32_t v : L.imp) pinned[v] = 1;
    Vec<uint8_t> act; // 0 kept, 1 merged away, 2 the first member: the group's load goes here
    Vec<Ref> ren;     // per vreg: its tuple component, v kNoV if none
    struct Group {
        uint32_t base, tuple;
        uint8_t words;
    };
    Vec<Group> grp;
    Vec<uint32_t> gidx;
    if (!act.resize(n) || !gidx.resize(n) || !ren.resize(nv)) return "out of memory";
    for (uint8_t& a : act) a = 0;
    for (Ref& r : ren) r = Ref{};
    auto loadable = [&](const LInst& in) {
        const Ref r = in.slot[0];
        return r.v != kNoV && !r.sub && !r.half && L.vregs[r.v].size == 1 && L.vregs[r.v].fixed < 0 && ndef[r.v] == 1 &&
               !pinned[r.v];
    };
    for (size_t b = 0; b < lv.nb; ++b) {
        const uint32_t end = lv.bstart[b + 1];
        for (uint32_t i = lv.bstart[b]; i < end; ++i) {
            const int64_t off = ld_l_off(L.code[i]);
            if (off < 0 || act[i] || !loadable(L.code[i])) continue;
            for (uint8_t words = 4; words >= 2; words = static_cast<uint8_t>(words / 2)) {
                const uint32_t base = static_cast<uint32_t>(off) & ~(4u * words - 1);
                uint32_t mem[4] = {};
                uint8_t have = 0;
                // members while nothing writes the group's bytes (other loads of them may stay)
                for (uint32_t j = i; j < end && have != (1u << words) - 1; ++j) {
                    uint32_t a0, a1;
                    if (!l_range(L.code[j], a0, a1) || a1 <= base || a0 >= base + 4 * words) continue;
                    const int64_t o = ld_l_off(L.code[j]);
                    if (o < 0) {
                        if ((hi(L.code[j].bits) >> 29) == 3) break; // a store
                        continue;
                    }
                    const uint32_t w = static_cast<uint32_t>(o - base) / 4;
                    if (act[j] || ((have >> w) & 1) || !loadable(L.code[j])) continue;
                    mem[w] = j, have |= static_cast<uint8_t>(1u << w);
                }
                if (have != (1u << words) - 1) continue;
                const uint32_t t = L.vreg(words);
                for (uint8_t k = 0; k < words; ++k) act[mem[k]] = 1, ren[L.code[mem[k]].slot[0].v] = Ref{t, k, 0};
                act[i] = 2, gidx[i] = static_cast<uint32_t>(grp.size());
                if (!grp.push(Group{base, t, words}) || L.vregs.failed()) return "out of memory";
                break;
            }
        }
    }
    if (grp.empty()) return nullptr;
    size_t w = 0;
    for (size_t i = 0; i < n; ++i) {
        if (act[i] == 1) continue;
        LInst in = L.code[i];
        if (act[i] == 2) {
            const Group& g = grp[gidx[i]];
            in.bits = (g80::ld_l(0, g.base) & ~(Insn{7} << 53)) | Insn{g.words == 4 ? 5u : 4u} << 53; // b128 / b64
            in.slot[0] = Ref{g.tuple, 0, 0};
        } else {
            for (Ref& r : in.slot)
                if (r.v != kNoV && r.v < nv && ren[r.v].v != kNoV) r = Ref{ren[r.v].v, static_cast<uint8_t>(ren[r.v].sub + r.sub), r.half};
        }
        L.code[w++] = in;
    }
    return L.code.resize(w) ? nullptr : "out of memory";
}

// Copies into and out of texture tuples (Mesa nv50 RA coalesces the TEX operands with their values):
// "op $r ..; mov tuple.k $r" with $r dead after the copy becomes "op tuple.k ..", and "mov $d tuple.k" with the
// uses of $d in the block before $d dies renamed to tuple.k disappears. Only within a block and only for values
// that die there, so no live range grows beyond what the copies already held.
const char* tuple_moves(Lir& L) {
    Live lv;
    if (const char* e = liveness(L, lv)) return e;
    const size_t nv = L.vregs.size(), n = L.code.size();
    Vec<uint8_t> pinned, drop, touched;
    if (!pinned.resize(nv) || !drop.resize(n) || !touched.resize(nv)) return "out of memory";
    for (uint8_t& x : pinned) x = 0;
    for (uint8_t& x : touched) x = 0;
    for (uint8_t& x : drop) x = 0;
    for (const uint32_t v : L.imp) pinned[v] = 1;
    const g80::Insn kMov = g80::mov(0, 0);
    auto scalar = [&](const Ref& r) { return r.v != kNoV && !r.sub && !r.half && L.vregs[r.v].size == 1 && L.vregs[r.v].fixed < 0 && !pinned[r.v]; };
    auto reads = [&](const LInst& in, uint32_t v) {
        bool u = false;
        for_uses(L, in, [&](uint32_t x) { u |= x == v; });
        return u;
    };
    auto writes = [&](const LInst& in, uint32_t v) {
        bool d = false;
        for_defs(in, [&](uint32_t x) { d |= x == v; });
        return d;
    };
    // v holds no value needed after instruction i of block b: killed later in the block before a read, or not live out
    auto dead_after = [&](size_t b, uint32_t i, uint32_t v, uint32_t& stop) {
        const uint32_t end = lv.bstart[b + 1];
        for (uint32_t j = i + 1; j < end; ++j) {
            const LInst& in = L.code[j];
            if (drop[j]) continue;
            if (reads(in, v)) return false;
            if (writes(in, v)) {
                stop = j;
                return !in.partial && !in.predicated();
            }
        }
        stop = end;
        return !((lv.lout[b * lv.words + v / 32] >> (v % 32)) & 1);
    };
    bool any = false;
    for (size_t b = 0; b < lv.nb; ++b)
        for (uint32_t i = lv.bstart[b]; i < lv.bstart[b + 1]; ++i) {
            LInst& mv = L.code[i];
            if (mv.kind != Kind::kNormal || mv.bits != kMov || mv.defs != 1 || mv.predicated()) continue;
            const Ref d = mv.slot[0], s = mv.slot[1];
            if (d.v == kNoV || s.v == kNoV || d.half || s.half) continue;
            uint32_t stop;
            if (L.vregs[d.v].size > 1 && scalar(s)) { // argument: the def of s writes the component
                uint32_t j = i;
                while (j-- > lv.bstart[b] && !writes(L.code[j], s.v) && !reads(L.code[j], d.v)) {}
                if (j + 1 == lv.bstart[b] || j >= i) continue;
                LInst& x = L.code[j];
                if (x.kind != Kind::kNormal || x.defs != 1 || x.slot[0].v != s.v || x.slot[0].sub || x.partial || x.predicated() ||
                    drop[j] || reads(x, d.v) || !dead_after(b, i, s.v, stop))
                    continue;
                bool other = false; // s read only by the copy since its def
                for (uint32_t k = j + 1; k < i && !other; ++k) other = reads(L.code[k], s.v);
                for (unsigned k = 1; k < kSlots && !other; ++k) other = x.slot[k].v == s.v;
                if (other) continue;
                x.slot[0] = Ref{d.v, d.sub, 0};
                drop[i] = 1, touched[d.v] = 1, any = true;
            } else if (L.vregs[s.v].size > 1 && scalar(d) && !mv.partial) { // result: uses of d read the component
                if (!dead_after(b, i, d.v, stop)) continue;
                bool ok = stop == lv.bstart[b + 1] || !reads(L.code[stop], d.v);
                for (uint32_t k = i + 1; k < stop && ok; ++k) ok = drop[k] || !writes(L.code[k], s.v);
                if (stop < lv.bstart[b + 1]) ok = ok && !writes(L.code[stop], s.v);
                if (!ok) continue;
                for (uint32_t k = i + 1; k < stop; ++k)
                    for (Ref& r : L.code[k].slot)
                        if (r.v == d.v) r = Ref{s.v, static_cast<uint8_t>(s.sub + r.sub), r.half};
                drop[i] = 1, any = true;
            }
        }
    if (!any) return nullptr;
    size_t w = 0;
    for (size_t i = 0; i < n; ++i)
        if (!drop[i]) L.code[w++] = L.code[i];
    if (!L.code.resize(w)) return "out of memory";
    // The first write of a tuple whose arguments moved starts its value, the later ones keep the other components
    for (LInst& in : L.code)
        if ((in.defs & 1) && in.slot[0].v != kNoV && touched[in.slot[0].v] && in.kind == Kind::kNormal) {
            in.partial = touched[in.slot[0].v] == 2 || in.partial;
            if (touched[in.slot[0].v] == 1) in.partial = false, touched[in.slot[0].v] = 2;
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
