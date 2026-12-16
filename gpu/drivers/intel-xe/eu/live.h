// Intel EU shader compiler internals: register units, bit sets and block liveness
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/intel-xe/eu/cg_int.h"

namespace fb::xe::eu::cg {

// Bit sets of nv bits stored as rows of `words` words.
struct Sets {
    Vec<uint32_t> w;
    size_t words = 0;
    bool init(size_t rows, size_t nbits) {
        words = (nbits + 31) / 32;
        if (!w.resize(rows * words)) return false;
        for (uint32_t& x : w) x = 0;
        return true;
    }
    uint32_t* row(size_t r) { return w.data() + r * words; }
    const uint32_t* row(size_t r) const { return w.data() + r * words; }
};

inline void bset(uint32_t* b, uint32_t i) { b[i / 32] |= 1u << (i % 32); }
inline void bclr(uint32_t* b, uint32_t i) { b[i / 32] &= ~(1u << (i % 32)); }
inline bool bget(const uint32_t* b, uint32_t i) { return (b[i / 32] >> (i % 32)) & 1; }

template <class F> void for_bits(const uint32_t* b, size_t words, F f) {
    for (size_t w = 0; w < words; ++w)
        for (uint32_t x = b[w]; x; x &= x - 1) f(static_cast<uint32_t>(w * 32 + __builtin_ctz(x)));
}

// Register nodes: virtual registers first, then one fixed node per payload GRF. Liveness works on units, the single
// GRFs of all nodes.
struct Nodes {
    const Vec<VReg>& regs;
    uint32_t payload; // payload GRFs g2 .. payload - 1 take part, g0 and g1 stay reserved
    uint32_t mrfs;    // message payloads are in message registers when the generation has them
    Vec<uint32_t> base, node_of;
    uint32_t nv = 0, units = 0;

    bool init() {
        nv = static_cast<uint32_t>(regs.size());
        if (!base.resize(nv + size_t{payload})) return false;
        for (uint32_t v = 0; v < base.size(); ++v) base[v] = units, units += size_of(v);
        if (!node_of.reserve(units)) return false;
        for (uint32_t v = 0; v < base.size(); ++v)
            for (uint32_t k = 0; k < size_of(v); ++k) node_of.push(v);
        return true;
    }
    uint32_t size_of(uint32_t n) const { return n < nv ? regs[n].size : 1u; }
    bool in_mrf(uint32_t n) const {
        return mrfs && n < nv && (regs[n].kind == RegKind::kPayload || regs[n].kind == RegKind::kLastPayload);
    }

    template <class F> void src(const VInst& v, uint32_t s, F f) const {
        uint32_t first, n;
        if (!src_grfs(v.i, s, first, n)) return;
        if (v.vs[s] == kNoV) {
            for (uint32_t r = first; r < first + n && r < payload; ++r)
                if (r >= kFirstGrf) f(base[nv + r]);
            return;
        }
        for (uint32_t k = first; k < first + n && k < regs[v.vs[s]].size; ++k) f(base[v.vs[s]] + k);
    }
    template <class F> void defs(const VInst& v, F f) const {
        uint32_t first, n;
        if (v.vd == kNoV || !dst_grfs(v.i, first, n)) return;
        for (uint32_t k = first; k < first + n && k < regs[v.vd].size; ++k) f(base[v.vd] + k);
    }
    template <class F> void uses(const VInst& v, F f) const {
        for (uint32_t s = 0; s < 3; ++s) src(v, s, f);
        if (def_reads(v)) defs(v, f);
    }
};

struct Liveness {
    Vec<CfgBlock> bl;
    Vec<CfgEdge> edges;
    Vec<uint32_t> block_of;
    Sets in, out;
};

const char* liveness(const Vec<VInst>& code, const Nodes& N, Liveness& L);

} // namespace fb::xe::eu::cg
