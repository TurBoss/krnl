// Shared NVIDIA code-generator LIR core, block liveness, live-hull intervals, and index heap sort
// Shared by SM20 (Fermi) and G80 (Tesla) shader code generators.
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "core/vec.h"

namespace fb::nv_cg {

using gpu::Vec;

inline constexpr uint32_t kNoV = 0xffffffffu;
inline constexpr unsigned kSlots = 4;

struct VReg {
    uint8_t size = 1;     // consecutive registers
    int8_t fixed = -1;    // precolored register
    bool nospill = false; // spill temporaries and precolored registers
};

struct Interval {
    uint32_t start = kNoV, end = 0;
};

// Blocks and per-vreg block liveness (bitsets of words per block)
struct Live {
    Vec<uint32_t> bstart; // block first instructions, plus the code size
    Vec<uint32_t> lin, lout;
    size_t nb = 0, words = 0;
};

// Heap sort of indices by key (no allocation)
template <class Key> void sort_idx(uint32_t* a, size_t n, Key key) {
    auto sift = [&](size_t i, size_t m) {
        for (;;) {
            size_t c = 2 * i + 1;
            if (c >= m) return;
            if (c + 1 < m && key(a[c]) < key(a[c + 1])) ++c;
            if (!(key(a[i]) < key(a[c]))) return;
            const uint32_t t = a[i];
            a[i] = a[c], a[c] = t, i = c;
        }
    };
    for (size_t i = n / 2; i-- > 0;) sift(i, n);
    for (size_t m = n; m > 1;) {
        --m;
        const uint32_t t = a[0];
        a[0] = a[m], a[m] = t;
        sift(0, m);
    }
}

// Shared LIR container parameterized by backend instruction type and encoding word type.
template <class LInst, class Insn, class Kind>
struct LirBase {
    Vec<LInst> code;
    Vec<VReg> vregs;
    Vec<uint32_t> imp;
    uint32_t labels = 0;
    uint32_t local_bytes = 0; // temp arrays; spill slots are appended by the allocator

    uint32_t vreg(uint8_t size = 1) {
        VReg r;
        r.size = size;
        vregs.push(r);
        return static_cast<uint32_t>(vregs.size() - 1);
    }
    uint32_t fixed(uint8_t phys) {
        VReg r;
        r.fixed = static_cast<int8_t>(phys), r.nospill = true;
        vregs.push(r);
        return static_cast<uint32_t>(vregs.size() - 1);
    }
    uint32_t label() { return labels++; }
    LInst& put(Insn bits, Kind k = Kind::kNormal, uint32_t target = 0) {
        LInst i;
        i.bits = bits, i.kind = k, i.target = target;
        if (!code.push(i)) return sink_ = i; // failed() reports it
        return code.back();
    }
    void place(uint32_t l) { put(0, Kind::kLabel, l); }
    [[nodiscard]] bool failed() const { return code.failed() || vregs.failed() || imp.failed(); }

private:
    LInst sink_;
};

// Per-instruction uses and defs (whole vregs; tuples are one unit); partial and predicated defs also read.
template <class Lir, class LInst, class F>
inline void for_uses(const Lir& L, const LInst& in, F&& f) {
    for (unsigned s = 0; s < kSlots; ++s) {
        if (in.slot[s].v == kNoV) continue;
        const bool def = (in.defs >> s) & 1;
        if (!def || in.partial || in.predicated()) f(in.slot[s].v);
    }
    for (uint32_t k = 0; k < in.imp_n; ++k) f(L.imp[in.imp_off + k]);
}

template <class LInst, class F>
inline void for_defs(const LInst& in, F&& f) {
    for (unsigned s = 0; s < kSlots; ++s)
        if (in.slot[s].v != kNoV && ((in.defs >> s) & 1)) f(in.slot[s].v);
}

// Computes CFG basic blocks and backward bitset liveness (live-in / live-out per block).
// `succ_fn(last_inst, lblock, fall, s0, s1)` fills up to two successor block indices (kNoV if none).
template <class Lir, class EndsBlock, class SuccFn>
inline const char* compute_liveness(const Lir& L, Live& lv, EndsBlock&& ends_block, SuccFn&& succ_fn) {
    using Kind = decltype(L.code[0].kind);
    const size_t n = L.code.size(), nv = L.vregs.size();
    Vec<uint32_t>& bstart = lv.bstart;
    Vec<uint32_t> lblock;
    bstart.clear();
    if (!lblock.resize(L.labels)) return "out of memory";
    for (uint32_t& b : lblock) b = kNoV;
    for (size_t i = 0; i < n; ++i) {
        const auto& in = L.code[i];
        const bool lead = i == 0 || in.kind == Kind::kLabel || ends_block(L.code[i - 1].kind);
        if (lead && (bstart.empty() || bstart.back() != i)) bstart.push(static_cast<uint32_t>(i));
        if (in.kind == Kind::kLabel) lblock[in.target] = static_cast<uint32_t>(bstart.size() - 1);
    }
    const size_t nb = lv.nb = bstart.size();
    if (!bstart.push(static_cast<uint32_t>(n))) return "out of memory";

    Vec<uint32_t> succ;
    if (!succ.resize(nb * 2)) return "out of memory";
    for (size_t b = 0; b < nb; ++b) {
        const auto& last = L.code[bstart[b + 1] - 1];
        uint32_t s0 = kNoV, s1 = kNoV;
        const uint32_t fall = b + 1 < nb ? static_cast<uint32_t>(b + 1) : kNoV;
        succ_fn(last, lblock, fall, s0, s1);
        succ[b * 2] = s0, succ[b * 2 + 1] = s1;
    }

    const size_t words = lv.words = nv / 32 + 1;
    Vec<uint32_t> use, def;
    Vec<uint32_t>& lin = lv.lin;
    Vec<uint32_t>& lout = lv.lout;
    if (!use.resize(nb * words) || !def.resize(nb * words) || !lin.resize(nb * words) || !lout.resize(nb * words))
        return "out of memory";
    for (size_t i = 0; i < nb * words; ++i) use[i] = def[i] = lin[i] = lout[i] = 0;
    for (size_t b = 0; b < nb; ++b) {
        uint32_t* u = &use[b * words];
        uint32_t* d = &def[b * words];
        for (uint32_t i = bstart[b]; i < bstart[b + 1]; ++i) {
            const auto& in = L.code[i];
            for_uses(L, in, [&](uint32_t v) {
                if (!((d[v / 32] >> (v % 32)) & 1)) u[v / 32] |= 1u << (v % 32);
            });
            for_defs(in, [&](uint32_t v) {
                if (!in.partial && !in.predicated()) d[v / 32] |= 1u << (v % 32);
            });
        }
    }
    for (bool changed = true; changed;) {
        changed = false;
        for (size_t b = nb; b-- > 0;) {
            uint32_t* o = &lout[b * words];
            for (unsigned k = 0; k < 2; ++k) {
                const uint32_t s = succ[b * 2 + k];
                if (s == kNoV) continue;
                const uint32_t* si = &lin[s * words];
                for (size_t w = 0; w < words; ++w) o[w] |= si[w];
            }
            uint32_t* li = &lin[b * words];
            const uint32_t* u = &use[b * words];
            const uint32_t* d = &def[b * words];
            for (size_t w = 0; w < words; ++w) {
                const uint32_t x = u[w] | (o[w] & ~d[w]);
                if (x != li[w]) li[w] = x, changed = true;
            }
        }
    }
    return nullptr;
}

// Builds linear-scan live hulls (use at 2i, def at 2i+1, or 2i when early_clobber is present and true).
template <class Lir>
inline const char* compute_intervals(const Lir& L, const Live& lv, Vec<Interval>& iv) {
    const size_t n = L.code.size(), nv = L.vregs.size();
    if (!iv.resize(nv)) return "out of memory";
    for (Interval& x : iv) x = {};
    auto touch = [&](uint32_t v, uint32_t p) {
        if (p < iv[v].start) iv[v].start = p;
        if (p > iv[v].end) iv[v].end = p;
    };
    for (size_t i = 0; i < n; ++i) {
        const auto& in = L.code[i];
        const uint32_t p = static_cast<uint32_t>(2 * i);
        for_uses(L, in, [&](uint32_t v) { touch(v, p); });
        for_defs(in, [&](uint32_t v) {
            if constexpr (requires { in.early_clobber; }) {
                touch(v, in.early_clobber ? p : p + 1);
            }
            touch(v, p + 1);
        });
    }
    for (size_t b = 0; b < lv.nb; ++b)
        for (size_t w = 0; w < lv.words; ++w) {
            for (uint32_t m = lv.lin[b * lv.words + w]; m; m &= m - 1)
                touch(static_cast<uint32_t>(w * 32 + __builtin_ctz(m)), 2 * lv.bstart[b]);
            for (uint32_t m = lv.lout[b * lv.words + w]; m; m &= m - 1)
                touch(static_cast<uint32_t>(w * 32 + __builtin_ctz(m)), 2 * lv.bstart[b + 1] - 1);
        }
    return nullptr;
}

} // namespace fb::nv_cg
