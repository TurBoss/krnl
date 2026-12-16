// Intel EU shader compiler: list scheduling of basic blocks before register allocation
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/intel-xe/eu/live.h"

namespace fb::xe::eu::cg {
namespace {

constexpr const char kNoMem[] = "out of memory";

// Cycles until the result is usable, rough values of Mesa's brw_schedule_instructions.cpp
uint32_t latency(const Inst& i) {
    if (is_send(i.op)) return !i.rlen() ? 2 : i.sfid == kSfidSampler || i.sfid == kSfidDataCache1 ? 200 : 100;
    if (i.op == Op::kMath) return i.cmod == kMathIdivQ || i.cmod == kMathIdivR ? 40 : 22;
    return is_3src(i.op) ? 12 : 10;
}
uint32_t issue(const Inst& i) { return i.exec > 8 ? 2 : 1; }

constexpr uint32_t kMrfRoom = 15; // for payloads at a time, which leaves some for gaps

struct Edge {
    uint32_t to, wait; // the successor may issue wait cycles after this instruction
};

struct Scheduler {
    const Vec<VInst>& code;
    const Nodes& N;
    Liveness& L;
    const uint32_t limit;
    Vec<VInst> out;
    Vec<uint8_t> open; // payloads begun and not sent yet
    uint32_t msg_regs = 0; // message registers these take

    Vec<uint64_t> pairs;         // from << 32 | to, in the order of `waits`
    Vec<uint32_t> waits;
    Vec<uint32_t> head, degree, height, ready_at;
    Vec<Edge> succ;
    Vec<uint32_t> writer;        // per unit: last writer in the block + 1
    Vec<uint64_t> readers;       // unit << 32 | reader since the last write, chained through next
    Vec<uint32_t> read_head, next;
    Vec<uint32_t> left;          // per unit: reads still to come in the block
    Vec<uint8_t> live;

    bool init() {
        return out.reserve(code.size()) && writer.resize(N.units) && read_head.resize(N.units) && left.resize(N.units) &&
               live.resize(N.units) && open.resize(N.nv);
    }
    bool counted(uint32_t u) const { return !N.in_mrf(N.node_of[u]); }
    // Begins a payload that the message registers may not have room for beside the others
    bool crowds(const VInst& v) const {
        return v.vd != kNoV && N.in_mrf(v.vd) && !open[v.vd] && msg_regs && msg_regs + N.size_of(v.vd) > kMrfRoom;
    }
    void track(const VInst& v) {
        if (v.vd != kNoV && N.in_mrf(v.vd) && !open[v.vd]) open[v.vd] = 1, msg_regs += N.size_of(v.vd);
        if (is_send(v.i.op) && v.vs[0] != kNoV && N.in_mrf(v.vs[0]) && open[v.vs[0]]) open[v.vs[0]] = 0, msg_regs -= N.size_of(v.vs[0]);
    }
    void depend(uint32_t from, uint32_t to, uint32_t wait) {
        if (from != to) pairs.push(uint64_t{from} << 32 | to), waits.push(wait);
    }

    // Dependencies of instructions first .. last (block relative indices from 0)
    bool graph(uint32_t first, uint32_t n) {
        pairs.clear(), waits.clear(), readers.clear(), next.clear();
        uint32_t flag_w[2] = {0, 0}, mem_w = 0; // last writer + 1
        Vec<uint32_t> flag_r[2], mem_r;
        auto after = [&](Vec<uint32_t>& r, uint32_t to) {
            for (const uint32_t x : r) depend(x, to, 1);
            r.clear();
        };
        for (uint32_t k = 0; k < n; ++k) {
            const VInst& v = code[first + k];
            const Inst& i = v.i;
            N.uses(v, [&](uint32_t u) {
                if (writer[u]) depend(writer[u] - 1, k, latency(code[first + writer[u] - 1].i));
                readers.push(uint64_t{u} << 32 | k), next.push(read_head[u]);
                read_head[u] = static_cast<uint32_t>(readers.size());
            });
            const uint32_t f = i.flag ? 1 : 0; // f0.0, or the one of live pixels
            auto is_flag = [](const Reg& r) { return r.file == File::kArf && (r.nr & 0xf0) == kArfFlag; };
            auto which = [](const Reg& r) { return (r.nr & 1) || r.subnr ? 1u : 0u; };
            const bool flag_dst = is_flag(i.dst), flag_src = is_flag(i.src[0]);
            if (i.pred || flag_src) {
                const uint32_t x = flag_src ? which(i.src[0]) : f;
                if (flag_w[x]) depend(flag_w[x] - 1, k, 10);
                flag_r[x].push(k);
            }
            if (i.op == Op::kCmp || flag_dst) {
                const uint32_t w = flag_dst ? which(i.dst) : f;
                if (flag_w[w]) depend(flag_w[w] - 1, k, 1);
                after(flag_r[w], k);
                flag_w[w] = k + 1;
            }
            if (is_send(i.op)) { // writes stay in order with every access to memory, sampling is free
                if (!i.rlen() || (N.mrfs && i.sfid == kSfidUrb)) { // Gfx6 only writes URB entries
                    if (mem_w) depend(mem_w - 1, k, 1);
                    after(mem_r, k);
                    mem_w = k + 1;
                } else if (i.sfid == kSfidDataCache || i.sfid == kSfidRenderCache) {
                    if (mem_w) depend(mem_w - 1, k, 1);
                    mem_r.push(k);
                }
            }
            N.defs(v, [&](uint32_t u) {
                if (writer[u]) depend(writer[u] - 1, k, 1);
                for (uint32_t r = read_head[u]; r; r = next[r - 1]) depend(static_cast<uint32_t>(readers[r - 1]), k, 1);
                read_head[u] = 0, writer[u] = k + 1;
            });
        }
        for (uint32_t k = 0; k < n; ++k) {
            const VInst& v = code[first + k];
            N.uses(v, [&](uint32_t u) { read_head[u] = 0; });
            N.defs(v, [&](uint32_t u) { writer[u] = 0, read_head[u] = 0; });
        }
        // successors in CSR form
        head.clear(), degree.clear(), height.clear(), ready_at.clear(), succ.clear();
        if (!head.resize(n + 1) || !degree.resize(n) || !height.resize(n) || !ready_at.resize(n) || !succ.resize(pairs.size())) return false;
        for (const uint64_t p : pairs) ++head[(p >> 32) + 1], ++degree[static_cast<uint32_t>(p)];
        for (uint32_t k = 0; k < n; ++k) head[k + 1] += head[k];
        Vec<uint32_t> fill;
        if (!fill.append(head.data(), n)) return false;
        for (size_t e = 0; e < pairs.size(); ++e) succ[fill[pairs[e] >> 32]++] = {static_cast<uint32_t>(pairs[e]), waits[e]};
        for (uint32_t k = n; k-- > 0;) {
            height[k] = issue(code[first + k].i);
            for (uint32_t e = head[k]; e < head[k + 1]; ++e)
                if (height[succ[e].to] + succ[e].wait > height[k]) height[k] = height[succ[e].to] + succ[e].wait;
        }
        return !pairs.failed() && !waits.failed() && !readers.failed() && !next.failed() && !flag_r[0].failed() &&
               !flag_r[1].failed() && !mem_r.failed();
    }

    // Change of the registers in use by issuing v
    int32_t pressure(const VInst& v) const {
        int32_t d = 0;
        N.defs(v, [&](uint32_t u) { d += !live[u] && counted(u); });
        uint32_t seen[6], n = 0; // a unit read twice ends once
        N.uses(v, [&](uint32_t u) {
            if (!live[u] || left[u] != 1 || u >= N.units || !counted(u)) return;
            for (uint32_t k = 0; k < n; ++k)
                if (seen[k] == u) return;
            if (n < 6) seen[n++] = u;
            --d;
        });
        return d;
    }

    bool block(uint32_t b) {
        uint32_t first = L.bl[b].start, last = L.bl[b].end;
        while (first <= last && is_flow(code[first].i.op)) out.push(code[first++]);
        uint32_t end = last + 1;
        while (end > first && (is_flow(code[end - 1].i.op) || code[end - 1].i.eot)) --end;
        const uint32_t n = end > first ? end - first : 0;
        if (n > 1) {
            if (!graph(first, n)) return false;
            uint32_t used = 0;
            const uint32_t *in = L.in.row(b), *exits = L.out.row(b);
            for (uint32_t u = 0; u < N.units; ++u) {
                live[u] = bget(in, u), left[u] = bget(exits, u) ? 1u << 30 : 0;
                used += live[u] && counted(u);
            }
            for (uint32_t k = first; k <= last; ++k) {
                uint32_t last_seen = kNoV;
                N.uses(code[k], [&](uint32_t u) { left[u] += u != last_seen, last_seen = u; });
            }
            Vec<uint32_t> ready;
            for (uint32_t k = 0; k < n; ++k)
                if (!degree[k]) ready.push(k);
            uint32_t now = 0;
            for (uint32_t done = 0; done < n; ++done) {
                uint32_t best = 0;
                const bool tight = used >= limit;
                int32_t bp = 0;
                for (uint32_t r = 0; r < ready.size(); ++r) {
                    const uint32_t x = ready[r], y = ready[best];
                    const int32_t xp = tight ? pressure(code[first + x]) : 0;
                    const uint32_t xt = ready_at[x] > now ? ready_at[x] : now, yt = ready_at[y] > now ? ready_at[y] : now;
                    const bool xc = crowds(code[first + x]), yc = crowds(code[first + y]);
                    const bool better = xc != yc ? yc : tight && xp != bp ? xp < bp : xt != yt && !tight ? xt < yt
                                        : height[x] != height[y] && !tight ? height[x] > height[y] : x < y;
                    if (!r || better) best = r, bp = xp;
                }
                const uint32_t k = ready[best];
                ready[best] = ready.back(), ready.pop();
                const VInst& v = code[first + k];
                now = (ready_at[k] > now ? ready_at[k] : now) + issue(v.i);
                for (uint32_t e = head[k]; e < head[k + 1]; ++e) {
                    const uint32_t t = succ[e].to, at = now + succ[e].wait - 1;
                    if (at > ready_at[t]) ready_at[t] = at;
                    if (!--degree[t]) ready.push(t);
                }
                uint32_t last_seen = kNoV;
                N.uses(v, [&](uint32_t u) {
                    if (u == last_seen) return;
                    last_seen = u;
                    if (left[u] && !--left[u] && live[u]) live[u] = 0, used -= counted(u);
                });
                N.defs(v, [&](uint32_t u) {
                    if (!live[u] && left[u]) live[u] = 1, used += counted(u);
                });
                track(v);
                out.push(v);
                if (ready.failed()) return false;
            }
        } else if (n) {
            out.push(code[first]);
        }
        for (uint32_t k = end; k <= last; ++k) out.push(code[k]), track(code[k]);
        return !out.failed();
    }
};

} // namespace

const char* schedule(Vec<VInst>& code, const Vec<VReg>& regs, uint32_t payload, uint32_t limit, const Gen& g) {
    if (regs.empty() || code.empty()) return nullptr;
    Nodes N{regs, payload, g.mrfs, {}, {}};
    Liveness L;
    if (!N.init()) return kNoMem;
    if (const char* e = liveness(code, N, L)) return e;
    Scheduler s{code, N, L, limit, {}, {}, 0, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}};
    if (!s.init()) return kNoMem;
    for (uint32_t b = 0; b < L.bl.size(); ++b)
        if (!s.block(b)) return kNoMem;
    if (s.out.size() != code.size()) return "scheduler lost instructions";
    code = static_cast<Vec<VInst>&&>(s.out);
    return nullptr;
}

} // namespace fb::xe::eu::cg
