// Intel Gen12 register allocation: per GRF liveness, interference graph, Chaitin-Briggs colouring with sized registers
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/intel-xe/eu/cg_int.h"

namespace fb::xe::eu::cg {
namespace {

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
    const Vec<uint8_t>& size;
    uint32_t payload; // payload GRFs g2 .. payload - 1 take part, g0 and g1 stay reserved
    Vec<uint32_t> base, node_of;
    uint32_t nv = 0, units = 0;

    bool init() {
        nv = static_cast<uint32_t>(size.size());
        if (!base.resize(nv + size_t{payload})) return false;
        for (uint32_t v = 0; v < base.size(); ++v) base[v] = units, units += size_of(v);
        if (!node_of.reserve(units)) return false;
        for (uint32_t v = 0; v < base.size(); ++v)
            for (uint32_t k = 0; k < size_of(v); ++k) node_of.push(v);
        return true;
    }
    uint32_t size_of(uint32_t n) const { return n < nv ? size[n] : 1u; }

    template <class F> void src(const VInst& v, uint32_t s, F f) const {
        uint32_t first, n;
        if (!src_grfs(v.i, s, first, n)) return;
        if (v.vs[s] == kNoV) {
            for (uint32_t r = first; r < first + n && r < payload; ++r)
                if (r >= kFirstGrf) f(base[nv + r]);
            return;
        }
        for (uint32_t k = first; k < first + n && k < size[v.vs[s]]; ++k) f(base[v.vs[s]] + k);
    }
    template <class F> void defs(const VInst& v, F f) const {
        uint32_t first, n;
        if (v.vd == kNoV || !dst_grfs(v.i, first, n)) return;
        for (uint32_t k = first; k < first + n && k < size[v.vd]; ++k) f(base[v.vd] + k);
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

const char* liveness(const Vec<VInst>& code, const Nodes& N, Liveness& L) {
    if (const char* e = blocks_of(code, L.bl, L.edges, L.block_of)) return e;
    const size_t nb = L.bl.size(), nu = N.units;
    Sets use, def;
    if (!use.init(nb, nu) || !def.init(nb, nu) || !L.in.init(nb, nu) || !L.out.init(nb, nu)) return "out of memory";
    for (size_t b = 0; b < nb; ++b) {
        uint32_t *u = use.row(b), *d = def.row(b);
        for (uint32_t ip = L.bl[b].start; ip <= L.bl[b].end; ++ip) {
            N.uses(code[ip], [&](uint32_t x) {
                if (!bget(d, x)) bset(u, x);
            });
            N.defs(code[ip], [&](uint32_t x) { bset(d, x); });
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

// Node pairs, kept sorted and unique up to `done` so that repeated conflicts do not grow the list.
struct Edges {
    Vec<uint64_t> e;
    size_t limit = 1u << 16;
    void unique() {
        heap_sort(e.data(), e.size());
        size_t n = 0;
        for (size_t k = 0; k < e.size(); ++k)
            if (!n || e[n - 1] != e[k]) e[n++] = e[k];
        e.resize(n);
    }
    void add(uint32_t a, uint32_t b) {
        e.push(uint64_t{a} << 32 | b);
        e.push(uint64_t{b} << 32 | a);
        if (e.size() < limit) return;
        unique();
        if (e.size() > limit / 2) limit = e.size() * 2;
    }
};

// A wide instruction runs as two halves: the first half's result must not land on operands of the second.
bool halves_overlap(const VInst& v, uint32_t s, const Nodes& N) {
    if (is_send(v.i.op)) return true;
    const Reg& r = v.i.src[s];
    return v.vs[s] == kNoV || N.size_of(v.vs[s]) != 2 || N.size_of(v.vd) != 2 || r.vstride != 8 || r.width != 8 ||
           r.hstride != 1 || type_size(r.type) != 4 || type_size(v.i.dst.type) != 4 || v.i.dst.hstride != 1;
}

// Adjacency in CSR form plus the colouring state.
struct Graph {
    const Nodes& N;
    Vec<uint32_t> off, adj, cost, color;

    static uint32_t align(uint32_t size) { return size == 2 ? 2 : 1; }
    // Start positions of a register of size s that one of size t can block
    static uint32_t blocks(uint32_t s, uint32_t t) {
        const uint32_t a = align(s);
        return s == t && a == s ? 1 : (s + t - 1 + a - 1) / a;
    }

    bool build(Edges& E) {
        E.unique();
        const size_t n = N.base.size();
        if (!off.resize(n + 1) || !adj.reserve(E.e.size()) || !color.resize(n)) return false;
        for (const uint64_t e : E.e) {
            adj.push(static_cast<uint32_t>(e));
            ++off[(e >> 32) + 1];
        }
        for (size_t v = 0; v < n; ++v) off[v + 1] += off[v];
        E.e.reset();
        return !adj.failed();
    }

    // Colours all virtual registers with GRFs [kFirstGrf, hi); those without a free place are listed in failed.
    bool run(uint32_t hi, Vec<uint32_t>& failed) {
        const uint32_t nv = N.nv, none = kNoV;
        auto places = [&](uint32_t s) { return hi < kFirstGrf + s ? 0 : (hi - kFirstGrf - s) / align(s) + 1; };
        Vec<uint32_t> load, stack, low;
        Vec<uint8_t> state; // 0 waiting, 1 queued as colourable, 2 on the stack
        if (!load.resize(nv) || !state.resize(nv) || !stack.reserve(nv) || !low.reserve(nv)) return false;
        for (uint32_t v = 0; v < nv; ++v) {
            for (uint32_t a = off[v]; a < off[v + 1]; ++a) load[v] += blocks(N.size_of(v), N.size_of(adj[a]));
            state[v] = load[v] < places(N.size_of(v));
        }
        for (uint32_t v = nv; v-- > 0;)
            if (state[v]) low.push(v);
        for (uint32_t left = nv; left; --left) {
            uint32_t pick = none;
            if (!low.empty()) {
                pick = low.back(), low.pop();
            } else { // blocked: the register that is cheapest to spill for the room it frees, coloured if possible
                uint64_t pc = 0, pl = 1;
                for (uint32_t v = 0; v < nv; ++v)
                    if (!state[v] && (pick == none || uint64_t{cost[v]} * pl < pc * load[v])) pick = v, pc = cost[v], pl = load[v];
            }
            state[pick] = 2;
            stack.push(pick);
            for (uint32_t a = off[pick]; a < off[pick + 1]; ++a) {
                const uint32_t w = adj[a];
                if (w >= nv || state[w] == 2) continue;
                load[w] -= blocks(N.size_of(w), N.size_of(pick));
                if (!state[w] && load[w] < places(N.size_of(w))) state[w] = 1, low.push(w);
            }
        }
        for (uint32_t v = 0; v < color.size(); ++v) color[v] = v < nv ? none : v - nv;
        Vec<uint32_t> used;
        if (!used.resize((kGrfs + 31) / 32)) return false;
        for (size_t s = stack.size(); s-- > 0;) {
            const uint32_t v = stack[s], sz = N.size_of(v);
            for (uint32_t& w : used) w = 0;
            for (uint32_t a = off[v]; a < off[v + 1]; ++a)
                if (color[adj[a]] != none)
                    for (uint32_t k = 0; k < N.size_of(adj[a]); ++k) bset(used.data(), color[adj[a]] + k);
            uint32_t r = kFirstGrf;
            for (; r + sz <= hi; r += align(sz)) {
                bool free = true;
                for (uint32_t k = 0; k < sz; ++k) free &= !bget(used.data(), r + k);
                if (free) break;
            }
            if (r + sz <= hi) color[v] = r;
            else failed.push(v);
        }
        return !failed.failed();
    }
};

} // namespace

bool def_reads(const VInst& v) { return v.partial || (v.i.pred && v.i.op != Op::kSel); }

const char* blocks_of(const Vec<VInst>& code, Vec<CfgBlock>& bl, Vec<CfgEdge>& edges, Vec<uint32_t>& block_of) {
    Vec<Inst> ops;
    if (!ops.resize(code.size())) return "out of memory";
    for (size_t k = 0; k < code.size(); ++k) ops[k].op = code[k].i.op, ops[k].pred = code[k].i.pred;
    return build_cfg(ops, bl, edges, block_of);
}

const char* allocate(Vec<VInst>& code, const Vec<uint8_t>& size, uint32_t payload, uint32_t hi, uint32_t& scratch,
                     uint32_t& spilled) {
    spilled = 0;
    if (size.empty()) return nullptr;
    if (code.empty() || size.failed()) return "out of memory";
    Nodes N{size, payload, {}, {}};
    Liveness L;
    if (!N.init()) return "out of memory";
    if (const char* e = liveness(code, N, L)) return e;

    // Registers read before any write (IR temps start at 0) are zeroed at entry.
    uint32_t undef = 0;
    for_bits(L.in.row(0), L.in.words, [&](uint32_t u) { undef += N.node_of[u] < N.nv; });
    if (undef) {
        Vec<VInst> c;
        if (!c.reserve(code.size() + undef)) return "out of memory";
        for_bits(L.in.row(0), L.in.words, [&](uint32_t u) {
            const uint32_t v = N.node_of[u];
            if (v >= N.nv) return;
            VInst z;
            z.i.op = Op::kMov, z.i.nomask = true, z.vd = v;
            z.i.dst = grf(u - N.base[v], Type::kUD), z.i.src[0] = imm_ud(0);
            c.push(z);
        });
        for (const VInst& v : code) c.push(v);
        if (c.failed()) return "out of memory";
        code = static_cast<Vec<VInst>&&>(c);
        L = Liveness{};
        if (const char* e = liveness(code, N, L)) return e;
    }

    // Interference: a def conflicts with everything live after it. Spill costs weigh loops.
    Graph G{N, {}, {}, {}, {}};
    Edges E;
    Vec<uint32_t> live;
    if (!live.resize(L.out.words) || !G.cost.resize(N.nv)) return "out of memory";
    uint32_t weight = 1;
    for (const VInst& v : code) {
        if (v.i.op == Op::kDo && weight < 1u << 15) weight <<= 3;
        if (v.i.op == Op::kWhile && weight > 1) weight >>= 3;
        for (uint32_t s = 0; s < 3; ++s)
            if (v.vs[s] != kNoV) G.cost[v.vs[s]] += weight;
        if (v.vd != kNoV) G.cost[v.vd] += weight;
    }
    for (size_t b = 0; b < L.bl.size(); ++b) {
        for (size_t w = 0; w < live.size(); ++w) live[w] = L.out.row(b)[w];
        for (uint32_t ip = L.bl[b].end + 1; ip-- > L.bl[b].start;) {
            const VInst& v = code[ip];
            uint32_t first, n;
            if (v.vd != kNoV && dst_grfs(v.i, first, n)) {
                uint32_t last = kNoV;
                auto conflict = [&](uint32_t u) {
                    const uint32_t x = N.node_of[u];
                    if (x != v.vd && x != last) E.add(v.vd, x);
                    last = x;
                };
                for_bits(live.data(), live.size(), conflict);
                if (v.i.exec > 8 || is_send(v.i.op))
                    for (uint32_t s = 0; s < 3; ++s)
                        if (halves_overlap(v, s, N)) N.src(v, s, conflict);
                if (!def_reads(v)) N.defs(v, [&](uint32_t u) { bclr(live.data(), u); });
            }
            N.uses(v, [&](uint32_t u) { bset(live.data(), u); });
        }
    }
    if (E.e.failed() || !G.build(E)) return "out of memory";

    Vec<uint32_t> failed;
    if (!G.run(hi, failed)) return "out of memory";
    Spill sp;
    if (!failed.empty()) { // again, leaving registers for the values in scratch memory
        uint32_t unit = 1;
        for (const uint8_t s : size) unit = s > unit ? s : unit;
        if (hi < payload + Spill::regs(unit)) return kNoRoom;
        sp.unit = unit, sp.first = hi - Spill::regs(unit), sp.base = (scratch + kGrfBytes - 1) & ~(kGrfBytes - 1);
        if (!sp.slot.resize(N.nv)) return "out of memory";
        for (uint32_t& x : sp.slot) x = kNoV;
        failed.clear();
        if (!G.run(sp.first, failed)) return "out of memory";
        for (const uint32_t v : failed) sp.slot[v] = sp.bytes, sp.bytes += size[v] * kGrfBytes;
        if (sp.base + sp.bytes > kMaxScratch) return "spilled registers exceed the scratch space";
        spilled = static_cast<uint32_t>(failed.size());
        scratch = sp.base + sp.bytes;
        if (const char* e = insert_spills(code, size, sp)) return e;
    }
    for (VInst& v : code) {
        if (v.vd != kNoV) v.i.dst.nr = static_cast<uint8_t>(v.i.dst.nr + G.color[v.vd]);
        for (uint32_t s = 0; s < 3; ++s)
            if (v.vs[s] != kNoV) v.i.src[s].nr = static_cast<uint8_t>(v.i.src[s].nr + G.color[v.vs[s]]);
    }
    return nullptr;
}

} // namespace fb::xe::eu::cg
