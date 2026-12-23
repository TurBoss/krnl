// V3D shader compiler: liveness, dead code removal and graph colouring register allocation
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "cg_lir.h"

namespace fb::v3d::cg {
namespace {

using gpu::Vec;

struct Bits {
    Vec<uint64_t> w;
    uint32_t words = 0;
    bool init(uint32_t sets, uint32_t n) {
        words = (n + 63) / 64;
        return w.resize(size_t(sets) * words);
    }
    uint64_t* set(uint32_t i) { return w.data() + size_t(i) * words; }
};

inline bool test(const uint64_t* s, uint32_t v) { return s[v >> 6] >> (v & 63) & 1; }
inline void add(uint64_t* s, uint32_t v) { s[v >> 6] |= 1ull << (v & 63); }
inline void del(uint64_t* s, uint32_t v) { s[v >> 6] &= ~(1ull << (v & 63)); }

template <class Fn> void each_use(const Inst& i, Fn fn) {
    for (int s = 0; s < num_src(i); ++s)
        if (i.src[s].k == Opd::K::kV) fn(i.src[s].v);
    if (i.kind == Inst::Kind::kAlu && cond_write(i) && i.dst.k == Dst::K::kV) fn(i.dst.v);
}
template <class Fn> void each_def(const Inst& i, Fn fn) {
    if (i.kind == Inst::Kind::kAlu && i.dst.k == Dst::K::kV) fn(i.dst.v);
    if (i.kind == Inst::Kind::kSig && i.sig_dst.k == Dst::K::kV) fn(i.sig_dst.v);
}
inline bool kills(const Inst& i) { return !(i.kind == Inst::Kind::kAlu && cond_write(i)); }

bool falls_through(const Func& f, uint32_t b) {
    const uint32_t e = f.block_end(b);
    if (e == f.block_start[b]) return true;
    const Inst& l = f.code[e - 1];
    if (l.kind == Inst::Kind::kBranch && l.bcond == qpu::BranchCond::kAlways) return false;
    return !(l.kind == Inst::Kind::kSig && (l.flags & kThrend));
}

// Live-in and live-out sets of every block
struct Live {
    Bits in, out;
    bool run(const Func& f) {
        const uint32_t nb = f.blocks(), nv = static_cast<uint32_t>(f.vregs.size());
        Bits use, def;
        if (!in.init(nb, nv) || !out.init(nb, nv) || !use.init(nb, nv) || !def.init(nb, nv)) return false;
        for (uint32_t b = 0; b < nb; ++b) {
            uint64_t* u = use.set(b);
            uint64_t* d = def.set(b);
            for (uint32_t i = f.block_start[b]; i < f.block_end(b); ++i) {
                const Inst& x = f.code[i];
                each_use(x, [&](uint32_t v) {
                    if (!test(d, v)) add(u, v);
                });
                if (kills(x)) each_def(x, [&](uint32_t v) { add(d, v); });
            }
        }
        for (bool changed = true; changed;) {
            changed = false;
            for (uint32_t b = nb; b-- > 0;) {
                uint64_t* o = out.set(b);
                auto merge = [&](uint32_t s) {
                    const uint64_t* si = in.set(s);
                    for (uint32_t k = 0; k < in.words; ++k) o[k] |= si[k];
                };
                if (falls_through(f, b) && b + 1 < nb) merge(b + 1);
                const uint32_t e = f.block_end(b);
                if (e > f.block_start[b] && f.code[e - 1].kind == Inst::Kind::kBranch) merge(f.code[e - 1].target);
                uint64_t* ii = in.set(b);
                const uint64_t* u = use.set(b);
                const uint64_t* d = def.set(b);
                for (uint32_t k = 0; k < in.words; ++k) {
                    const uint64_t n = u[k] | (o[k] & ~d[k]);
                    if (n != ii[k]) ii[k] = n, changed = true;
                }
            }
        }
        return true;
    }
};

bool pure(const Inst& i) {
    if (i.kind != Inst::Kind::kAlu || i.dst.k != Dst::K::kV) return false;
    if (i.pf != qpu::PushFlag::kNone || i.uf != qpu::UpdateFlag::kNone) return false;
    if (i.flags & (kTmu | kRtop)) return false;
    return !(i.flags & kVpm) || (i.unit == Unit::kAdd && i.aop == AddOp::kLdvpmvIn);
}

bool dce(Func& f) {
    Vec<uint32_t> uses;
    Vec<uint8_t> gone;
    if (!uses.resize(f.vregs.size()) || !gone.resize(f.code.size())) return false;
    for (bool changed = true; changed;) {
        changed = false;
        for (uint32_t& u : uses) u = 0;
        for (uint32_t i = 0; i < f.code.size(); ++i)
            if (!gone[i]) each_use(f.code[i], [&](uint32_t v) { ++uses[v]; });
        for (uint32_t i = 0; i < f.code.size(); ++i) {
            Inst& x = f.code[i];
            if (gone[i]) continue;
            if (pure(x) && !uses[x.dst.v]) {
                gone[i] = 1, changed = true;
            } else if (x.kind == Inst::Kind::kSig && x.sig_dst.k == Dst::K::kV && !uses[x.sig_dst.v]) {
                if (x.sig & qpu::sig::kLdunifrf) gone[i] = 1;
                else x.sig_dst = Dst{};
                changed = true;
            }
        }
    }
    uint32_t n = 0, b = 0;
    for (uint32_t i = 0; i < f.code.size(); ++i) {
        while (b < f.blocks() && f.block_start[b] == i) f.block_start[b++] = n;
        if (!gone[i]) f.code[n++] = f.code[i];
    }
    while (b < f.blocks()) f.block_start[b++] = n;
    return f.code.resize(n);
}

} // namespace

bool prepare(Func& f, const char** why) {
    Live live;
    if (!live.run(f)) return *why = "out of memory", false;
    // reads of never written values (variables written under a condition) start from 0
    Vec<Inst> init;
    const uint64_t* in0 = live.in.set(0);
    for (uint32_t v = 0; v < f.vregs.size(); ++v) {
        if (!test(in0, v) || f.vregs[v].fixed >= 0) continue;
        Inst i;
        i.unit = Unit::kMov, i.dst = dvreg(v), i.src[0] = simm(0);
        if (!init.push(i)) return *why = "out of memory", false;
    }
    if (!init.empty()) {
        Vec<Inst> code;
        if (!code.append(init.data(), init.size()) || !code.append(f.code.data(), f.code.size()))
            return *why = "out of memory", false;
        f.code = static_cast<Vec<Inst>&&>(code);
        for (uint32_t b = 1; b < f.blocks(); ++b) f.block_start[b] += static_cast<uint32_t>(init.size());
    }
    if (!dce(f)) return *why = "out of memory", false;
    return true;
}

bool allocate(const Func& f, uint32_t threads, Vec<Loc>& loc, const char** why) {
    const uint32_t nv = static_cast<uint32_t>(f.vregs.size());
    const bool v71 = f.ver == qpu::kVer71;
    // 64 registers with one or two threads, 32 with four (Mesa vir_register_allocate.c)
    const uint32_t nrf = threads >= 4 ? 32 : 64, first_rf = v71 ? 1 : 0, nacc = v71 ? 0 : 5;
    constexpr uint32_t kAccBase = 64;
    Live live;
    if (!live.run(f)) return *why = "out of memory", false;
    Vec<uint8_t> rf_only, seen;
    Vec<uint64_t> edges;
    if (!rf_only.resize(nv) || !seen.resize(nv)) return *why = "out of memory", false;
    for (uint32_t v = 0; v < nv; ++v) rf_only[v] = (f.vregs[v].flags & kRfOnly) || f.vregs[v].fixed >= 0;
    Vec<uint64_t> cur;
    if (!cur.resize(live.in.words)) return *why = "out of memory", false;
    for (uint32_t b = 0; b < f.blocks(); ++b) {
        for (uint32_t k = 0; k < live.in.words; ++k) cur[k] = live.out.set(b)[k];
        for (uint32_t i = f.block_end(b); i-- > f.block_start[b];) {
            const Inst& x = f.code[i];
            // accumulators do not survive a thread switch (Mesa qpu_schedule.c)
            if (x.kind == Inst::Kind::kSig && (x.sig & qpu::sig::kThrsw))
                for (uint32_t k = 0; k < live.in.words; ++k)
                    for (uint64_t m = cur[k]; m; m &= m - 1) rf_only[k * 64 + uint32_t(__builtin_ctzll(m))] = 1;
            each_def(x, [&](uint32_t d) {
                seen[d] = 1;
                for (uint32_t k = 0; k < live.in.words; ++k)
                    for (uint64_t m = cur[k]; m; m &= m - 1) {
                        const uint32_t o = k * 64 + uint32_t(__builtin_ctzll(m));
                        if (o == d) continue;
                        const uint32_t lo = o < d ? o : d, hi = o < d ? d : o;
                        if (!edges.push(uint64_t(lo) << 32 | hi)) return;
                    }
                if (kills(x)) del(cur.data(), d);
            });
            each_use(x, [&](uint32_t u) {
                seen[u] = 1;
                add(cur.data(), u);
            });
        }
    }
    if (edges.failed()) return *why = "out of memory", false;
    sort(edges.data(), edges.size());
    uint32_t ne = 0;
    for (uint32_t i = 0; i < edges.size(); ++i)
        if (!ne || edges[i] != edges[ne - 1]) edges[ne++] = edges[i];
    Vec<uint32_t> start, adj, deg;
    if (!start.resize(nv + 1) || !adj.resize(size_t(ne) * 2) || !deg.resize(nv)) return *why = "out of memory", false;
    for (uint32_t i = 0; i < ne; ++i) ++start[uint32_t(edges[i] >> 32) + 1], ++start[uint32_t(edges[i]) + 1];
    for (uint32_t v = 0; v < nv; ++v) start[v + 1] += start[v];
    for (uint32_t v = 0; v < nv; ++v) deg[v] = 0;
    for (uint32_t i = 0; i < ne; ++i) {
        const uint32_t a = uint32_t(edges[i] >> 32), c = uint32_t(edges[i]);
        adj[start[a] + deg[a]++] = c;
        adj[start[c] + deg[c]++] = a;
    }
    edges.reset();

    // Chaitin-Briggs simplification with optimistic colouring, no spilling
    const uint32_t k_rf = nrf - first_rf, k_any = k_rf + nacc;
    auto K = [&](uint32_t v) { return rf_only[v] ? k_rf : k_any; };
    Vec<uint8_t> removed;
    Vec<uint32_t> stack, work;
    if (!removed.resize(nv)) return *why = "out of memory", false;
    uint32_t left = 0;
    for (uint32_t v = 0; v < nv; ++v) {
        if (!seen[v] || f.vregs[v].fixed >= 0) {
            removed[v] = 1;
            continue;
        }
        ++left;
        if (deg[v] < K(v) && !work.push(v)) return *why = "out of memory", false;
    }
    // degrees count only the neighbours still in the graph; fixed ones stay
    for (uint32_t v = 0; v < nv; ++v) {
        if (removed[v]) continue;
        uint32_t d = 0;
        for (uint32_t e = start[v]; e < start[v + 1]; ++e) d += !removed[adj[e]] || f.vregs[adj[e]].fixed >= 0;
        deg[v] = d;
    }
    work.clear();
    for (uint32_t v = 0; v < nv; ++v)
        if (!removed[v] && deg[v] < K(v) && !work.push(v)) return *why = "out of memory", false;
    while (left) {
        uint32_t v = kNone;
        while (!work.empty()) {
            const uint32_t w = work.back();
            work.pop();
            if (!removed[w]) {
                v = w;
                break;
            }
        }
        if (v == kNone) {
            uint32_t best = 0;
            for (uint32_t w = 0; w < nv; ++w)
                if (!removed[w] && (v == kNone || deg[w] > best)) v = w, best = deg[w];
        }
        removed[v] = 1, --left;
        if (!stack.push(v)) return *why = "out of memory", false;
        for (uint32_t e = start[v]; e < start[v + 1]; ++e) {
            const uint32_t n = adj[e];
            if (removed[n]) continue;
            if (deg[n]-- == K(n) && !work.push(n)) return *why = "out of memory", false;
        }
    }
    Vec<int16_t> color;
    if (!color.resize(nv) || !loc.resize(nv)) return *why = "out of memory", false;
    for (uint32_t v = 0; v < nv; ++v) color[v] = f.vregs[v].fixed >= 0 ? f.vregs[v].fixed : -1;
    while (!stack.empty()) {
        const uint32_t v = stack.back();
        stack.pop();
        uint64_t used_rf = 0;
        uint32_t used_acc = 0;
        for (uint32_t e = start[v]; e < start[v + 1]; ++e) {
            const int c = color[adj[e]];
            if (c < 0) continue;
            if (uint32_t(c) >= kAccBase) used_acc |= 1u << (c - kAccBase);
            else used_rf |= 1ull << c;
        }
        int pick = -1;
        if (!rf_only[v])
            for (uint32_t a = 0; a < nacc && pick < 0; ++a)
                if (!(used_acc >> a & 1)) pick = int(kAccBase + a);
        for (uint32_t r = first_rf; r < nrf && pick < 0; ++r)
            if (!(used_rf >> r & 1)) pick = int(r);
        if (pick < 0) return *why = "register allocation failed (no spilling)", false;
        color[v] = int16_t(pick);
    }
    for (uint32_t v = 0; v < nv; ++v) {
        const int c = color[v] < 0 ? int(first_rf) : color[v];
        loc[v].acc = uint32_t(c) >= kAccBase;
        loc[v].n = uint8_t(loc[v].acc ? c - kAccBase : c);
    }
    return true;
}

} // namespace fb::v3d::cg
