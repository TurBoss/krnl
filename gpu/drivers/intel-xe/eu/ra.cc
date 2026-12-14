// Intel Gen12 register allocation: block liveness, interference graph, Chaitin-Briggs colouring
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/intel-xe/eu/cg_int.h"

namespace fb::xe::eu::cg {
namespace {

bool def_reads(const VInst& v) { return v.partial || (v.i.pred && v.i.op != Op::kSel); }

template <class F> void for_uses(const VInst& v, F f) {
    for (uint32_t s = 0; s < 3; ++s)
        if (v.vs[s] != kNoV) f(v.vs[s]);
    if (v.vd != kNoV && def_reads(v)) f(v.vd);
}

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

struct Liveness {
    Vec<CfgBlock> bl;
    Vec<CfgEdge> edges;
    Vec<uint32_t> block_of;
    Sets in, out;
};

const char* liveness(const Vec<VInst>& code, uint32_t nv, Liveness& L) {
    Vec<Inst> ops;
    if (!ops.resize(code.size())) return "out of memory";
    for (size_t k = 0; k < code.size(); ++k) ops[k].op = code[k].i.op, ops[k].pred = code[k].i.pred;
    if (const char* e = build_cfg(ops, L.bl, L.edges, L.block_of)) return e;
    const size_t nb = L.bl.size();
    Sets use, def;
    if (!use.init(nb, nv) || !def.init(nb, nv) || !L.in.init(nb, nv) || !L.out.init(nb, nv)) return "out of memory";
    for (size_t b = 0; b < nb; ++b) {
        uint32_t *u = use.row(b), *d = def.row(b);
        for (uint32_t ip = L.bl[b].start; ip <= L.bl[b].end; ++ip) {
            for_uses(code[ip], [&](uint32_t v) {
                if (!bget(d, v)) bset(u, v);
            });
            if (code[ip].vd != kNoV) bset(d, code[ip].vd);
        }
    }
    const size_t W = use.words;
    for (bool changed = true; changed;) {
        changed = false;
        for (size_t b = nb; b-- > 0;) {
            uint32_t* o = L.out.row(b);
            for (const CfgEdge& e : L.edges) {
                if (e.from != b) continue;
                const uint32_t* i = L.in.row(e.to);
                for (size_t w = 0; w < W; ++w) o[w] |= i[w];
            }
            uint32_t* in = L.in.row(b);
            const uint32_t *u = use.row(b), *d = def.row(b);
            for (size_t w = 0; w < W; ++w) {
                const uint32_t x = u[w] | (o[w] & ~d[w]);
                changed |= x != in[w];
                in[w] = x;
            }
        }
    }
    return nullptr;
}

void heap_sort(uint64_t* a, size_t n) {
    auto sift = [&](size_t i, size_t m) {
        for (;;) {
            size_t c = 2 * i + 1;
            if (c >= m) return;
            if (c + 1 < m && a[c] < a[c + 1]) ++c;
            if (!(a[i] < a[c])) return;
            const uint64_t t = a[i];
            a[i] = a[c], a[c] = t, i = c;
        }
    };
    for (size_t i = n / 2; i-- > 0;) sift(i, n);
    for (size_t m = n; m > 1; --m) {
        const uint64_t t = a[0];
        a[0] = a[m - 1], a[m - 1] = t;
        sift(0, m - 1);
    }
}

} // namespace

const char* allocate(Vec<VInst>& code, uint32_t nv, uint32_t lo, uint32_t hi, uint32_t& grfs) {
    grfs = lo;
    if (!nv) return nullptr;
    if (code.empty() || hi <= lo) return "no registers";
    Liveness L;
    if (const char* e = liveness(code, nv, L)) return e;

    // Registers read before any write (IR temps start at 0) are zeroed at entry.
    uint32_t undef = 0;
    for_bits(L.in.row(0), L.in.words, [&](uint32_t) { ++undef; });
    if (undef) {
        Vec<VInst> c;
        if (!c.reserve(code.size() + undef)) return "out of memory";
        for_bits(L.in.row(0), L.in.words, [&](uint32_t v) {
            VInst z;
            z.i.op = Op::kMov, z.i.dst = grf(0, Type::kUD), z.i.src[0] = imm_ud(0), z.vd = v;
            c.push(z);
        });
        for (const VInst& v : code) c.push(v);
        if (c.failed()) return "out of memory";
        code = static_cast<Vec<VInst>&&>(c);
        L = Liveness{};
        if (const char* e = liveness(code, nv, L)) return e;
    }

    // Interference: a def conflicts with everything live after it; edges are collected both ways.
    Vec<uint64_t> edges;
    Vec<uint32_t> live;
    if (!live.resize(L.out.words)) return "out of memory";
    for (size_t b = 0; b < L.bl.size(); ++b) {
        for (size_t w = 0; w < live.size(); ++w) live[w] = L.out.row(b)[w];
        for (uint32_t ip = L.bl[b].end + 1; ip-- > L.bl[b].start;) {
            const VInst& v = code[ip];
            if (v.vd != kNoV) {
                for_bits(live.data(), live.size(), [&](uint32_t x) {
                    if (x == v.vd) return;
                    edges.push(uint64_t{v.vd} << 32 | x);
                    edges.push(uint64_t{x} << 32 | v.vd);
                });
                if (!def_reads(v)) bclr(live.data(), v.vd);
            }
            for_uses(v, [&](uint32_t u) { bset(live.data(), u); });
        }
    }
    if (edges.failed()) return "out of memory";
    heap_sort(edges.data(), edges.size());
    // adjacency in CSR form
    Vec<uint32_t> off, adj;
    if (!off.resize(size_t{nv} + 1) || !adj.reserve(edges.size())) return "out of memory";
    for (uint32_t& x : off) x = 0;
    for (size_t k = 0; k < edges.size(); ++k) {
        if (k && edges[k] == edges[k - 1]) continue;
        adj.push(static_cast<uint32_t>(edges[k]));
        ++off[(edges[k] >> 32) + 1];
    }
    for (uint32_t v = 0; v < nv; ++v) off[v + 1] += off[v];
    edges.reset();

    // Simplify (lowest degree first, optimistic when blocked), then select the lowest free register.
    const uint32_t k = hi - lo;
    Vec<uint32_t> deg, stack, color, used;
    Vec<uint8_t> removed;
    if (!deg.resize(nv) || !removed.resize(nv) || !color.resize(nv) || !stack.reserve(nv) ||
        !used.resize((kGrfs + 31) / 32))
        return "out of memory";
    for (uint32_t v = 0; v < nv; ++v) deg[v] = off[v + 1] - off[v], removed[v] = 0;
    for (uint32_t left = nv; left; --left) {
        uint32_t pick = kNoV, maxv = kNoV;
        for (uint32_t v = 0; v < nv; ++v) {
            if (removed[v]) continue;
            if (deg[v] < k) {
                pick = v;
                break;
            }
            if (maxv == kNoV || deg[v] > deg[maxv]) maxv = v;
        }
        if (pick == kNoV) pick = maxv;
        removed[pick] = 1;
        stack.push(pick);
        for (uint32_t a = off[pick]; a < off[pick + 1]; ++a)
            if (!removed[adj[a]]) --deg[adj[a]];
    }
    for (uint32_t v = 0; v < nv; ++v) color[v] = kNoV;
    for (size_t s = stack.size(); s-- > 0;) {
        const uint32_t v = stack[s];
        for (uint32_t& w : used) w = 0;
        for (uint32_t a = off[v]; a < off[v + 1]; ++a)
            if (color[adj[a]] != kNoV) bset(used.data(), color[adj[a]]);
        uint32_t r = lo;
        while (r < hi && bget(used.data(), r)) ++r;
        if (r == hi) return "register pressure exceeds the available GRFs";
        color[v] = r;
        if (r + 1 > grfs) grfs = r + 1;
    }

    for (VInst& v : code) {
        if (v.vd != kNoV) v.i.dst.nr = static_cast<uint8_t>(color[v.vd]);
        for (uint32_t s = 0; s < 3; ++s)
            if (v.vs[s] != kNoV) v.i.src[s].nr = static_cast<uint8_t>(color[v.vs[s]]);
    }
    return nullptr;
}

} // namespace fb::xe::eu::cg
