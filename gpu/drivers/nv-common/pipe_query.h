// Shared NVIDIA programmable-pipeline query pool, orphan reclamation, query lifecycle, and TIC/TSC cache helpers
// Shared by Fermi (nv-fermi/pipe.cc) and Tesla (nv-tesla/pipe.cc).
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/mem.h"
#include "core/pipe.h"
#include "core/vec.h"
#include "drivers/nv-common/wait.h"
#include <stddef.h>
#include <stdint.h>

namespace fb::nv {

struct QSlot {
    uint64_t vram = 0;
    uint32_t seq = 0;
    bool fence = false; // seq is the fence sequence of a report without a sequence word
};

struct TexCache {
    uint32_t words[16]{};
    uint32_t idx = 0;
    bool valid = false;
};

// Updates a pipe-owned TIC/TSC descriptor cache ring entry when its 16 words change; returns hardware index.
template <class Device, class WaitSeq>
inline uint32_t tex_cache_update(Device& d, uint64_t txc_vram, uint32_t tex_accel, uint32_t tex_pipe, TexCache& tc,
                                 uint32_t* tex_seq, uint16_t* tex_owner, uint32_t& tex_next, uint16_t owner,
                                 const uint32_t (&w)[16], bool& written, WaitSeq&& wait_seq) {
    if (!(tc.valid && tex_owner[tc.idx] == owner && __builtin_memcmp(tc.words, w, sizeof(w)) == 0)) {
        const uint32_t i = tex_next;
        tex_next = (tex_next + 1) % tex_pipe;
        wait_seq(tex_seq[i]);
        const uint64_t at = uint64_t{tex_accel + i} * 32;
        for (uint32_t k = 0; k < 8; ++k) {
            d.vwr32(txc_vram + at + k * 4, w[k]);
            d.vwr32(txc_vram + 0x10000 + at + k * 4, w[8 + k]);
        }
        __builtin_memcpy(tc.words, w, sizeof(w));
        tc.idx = i, tc.valid = true;
        tex_owner[i] = owner;
        written = true;
    }
    return tex_accel + tc.idx;
}

struct HwQuery {
    gpu::Vec<QSlot> pend; // ended intervals whose reports are outstanding; timer/counters: begin and end pairs
    QSlot open{};         // occlusion: the end report's slot; timer: the begin report's slot
    bool active = false;
    bool fence = false;   // fence query completed via channel fence sequence
    bool timer = false;   // kTimeElapsed (pair of timestamp reports)
    bool stamp = false;   // kTimestamp (or fence-as-timestamp on Tesla)
    bool cpu = false;     // counted on the CPU (kCsInvocations, unimplemented stages)
    bool cs = false;      // kCsInvocations
    int8_t prims = -1;    // counter: index into kQueryGetCounter
    uint32_t seq = 0;     // fence: its sequence once ended
    uint64_t total = 0;
};

inline HwQuery* hwq(gpu::pipe::Query* q) { return reinterpret_cast<HwQuery*>(q); }

template <size_t N>
inline int q_counter_index(const abi::PipeQueryType (&types)[N], abi::PipeQueryType t) {
    for (size_t k = 0; k < N; ++k)
        if (types[k] == t) return static_cast<int>(k);
    return -1;
}

template <class Device, class FenceDone>
inline bool q_report_done(Device& d, const QSlot& s, uint32_t& count, FenceDone&& fence_done) {
    if (s.fence) return count = 0, fence_done(d, s.seq);
    volatile uint32_t* p = d.cpu32(s.vram);
    if (abi::le32_to_cpu(p[0]) != s.seq) return false;
    count = abi::le32_to_cpu(p[1]);
    return true;
}

template <class Device>
inline uint64_t q_report_count(Device& d, const QSlot& s) {
    volatile uint32_t* p = d.cpu32(s.vram);
    return abi::le32_to_cpu(p[0]) | uint64_t{abi::le32_to_cpu(p[1])} << 32;
}

template <class Device>
inline uint64_t q_report_time(Device& d, const QSlot& s) {
    volatile uint32_t* p = d.cpu32(s.vram);
    return abi::le32_to_cpu(p[2]) | uint64_t{abi::le32_to_cpu(p[3])} << 32;
}

// Reclaims completed orphan report slots, grows the 4 KiB CPU-visible report page pool if needed, and allocates one 16-byte slot.
template <class Device, class PipeCtx, class FenceDone>
inline bool q_slot_alloc(Device& d, PipeCtx& c, QSlot& s, FenceDone&& fence_done) {
    uint32_t n;
    for (size_t i = 0; i < c.qorphans.size();) {
        if (!q_report_done(d, c.qorphans[i], n, fence_done)) {
            ++i;
            continue;
        }
        if (!c.qfree.push(c.qorphans[i].vram)) return false;
        c.qorphans[i] = c.qorphans.back();
        c.qorphans.pop();
    }
    if (c.qfree.empty()) {
        constexpr uint64_t kPage = 0x1000;
        const auto m = d.alloc(d.cpu_heap, kPage, kPage);
        if (!m) return false;
        if (!c.qpages.push(m)) return d.cpu_heap.release(m.vram, m.size), false;
        for (uint64_t off = kPage; off; off -= 16)
            if (!c.qfree.push(m.vram + off - 16)) return false;
    }
    s.vram = c.qfree.back();
    c.qfree.pop();
    if (!++c.qseq) ++c.qseq;
    s.seq = c.qseq, s.fence = false;
    *d.cpu32(s.vram) = abi::cpu_to_le32(~s.seq); // not complete until the report lands
    return true;
}

// Report e (0 before, 1 after the draw) of each open counter interval; the pair joins it with the draw's fence.
template <class Device, class PipeCtx, uint32_t NCounters, class QueryGet, class NextSeq, class NoFn, class FenceDone>
inline bool q_prims_report(Device& d, PipeCtx& c, const gpu::pipe::State& st, const uint32_t (&gets)[NCounters],
                           uint32_t prim_count, QSlot (&pq)[NCounters][2], uint32_t e, QueryGet&& query_get,
                           NextSeq&& next_seq, NoFn&& no_fn, FenceDone&& fence_done) {
    for (uint32_t k = 0; k < NCounters; ++k) {
        HwQuery* h = c.prims[k];
        if (k < prim_count ? !st.count_prims : !st.count_stats) continue;
        if (!h || (e && !pq[k][0].vram)) continue;
        if ((!e && !h->pend.reserve(h->pend.size() + 2)) || !q_slot_alloc(d, c, pq[k][e], fence_done))
            return no_fn(d, "query report slot");
        if (!query_get(d, pq[k][e], gets[k])) return no_fn(d, "push buffer");
        if (!e) continue;
        pq[k][0].seq = pq[k][1].seq = next_seq(d), pq[k][0].fence = pq[k][1].fence = true;
        (void)h->pend.push(pq[k][0]), (void)h->pend.push(pq[k][1]); // reserved before the draw
    }
    return true;
}

template <size_t N>
inline gpu::pipe::Query* q_create(abi::PipeQueryType type, uint32_t stream, const abi::PipeQueryType (&counters)[N],
                                  bool supports_timer, bool supports_stamp, bool fence_as_stamp) {
    using T = abi::PipeQueryType;
    if (stream) return nullptr;
    const int counter = q_counter_index(counters, type);
    const bool timer = supports_timer && type == T::kTimeElapsed;
    const bool stamp = (supports_stamp && type == T::kTimestamp) || (fence_as_stamp && type == T::kFence);
    const bool fence = !fence_as_stamp && type == T::kFence;
    const bool cpu = type == T::kCsInvocations || type == T::kTcsPatches || type == T::kTesInvocations;
    if (type != T::kSamplesPassed && !fence && !timer && !stamp && counter < 0 && !cpu) return nullptr;
    HwQuery* h = gpu::make<HwQuery>();
    if (h) {
        h->fence = fence, h->timer = timer, h->stamp = stamp, h->cpu = cpu;
        h->cs = type == T::kCsInvocations;
        h->prims = static_cast<int8_t>(counter);
    }
    return reinterpret_cast<gpu::pipe::Query*>(h);
}

template <class Device, class PipeCtx>
inline void q_destroy(Device& d, PipeCtx* c, gpu::pipe::Query* q, HwQuery** cs_slot) {
    HwQuery* h = hwq(q);
    if (!h) return;
    if (!d.chan.lost && c) {
        for (const QSlot& s : h->pend) (void)c->qorphans.push(s);
        if (cs_slot && *cs_slot == h) *cs_slot = nullptr;
        if (h->prims >= 0 && c->prims[h->prims] == h) c->prims[h->prims] = nullptr;
        if (h->active && h->prims < 0 && !h->cpu && !h->fence) {
            if (h->timer) (void)c->qorphans.push(h->open);
            else if (!h->stamp) (void)c->qfree.push(h->open.vram); // no report was requested
        }
    }
    gpu::destroy(h);
}

template <class Device, class PipeCtx, class FenceDone, class FlushFn, class EmitTime, class EmitReset, class NoFn>
inline bool q_begin(Device& d, PipeCtx& c, gpu::pipe::Query* q, HwQuery*& cs_slot, FenceDone&& fence_done,
                    FlushFn&& flush_fn, EmitTime&& emit_time, EmitReset&& emit_reset, NoFn&& no_fn) {
    HwQuery* h = hwq(q);
    if (h->cpu) {
        if (h->active || (h->cs && cs_slot)) return no_fn(d, "compute query open");
        if (h->cs) cs_slot = h;
        return h->active = true;
    }
    if (h->fence) {
        if (h->active) return no_fn(d, "query open");
        return h->active = true;
    }
    if (h->prims >= 0) {
        if (h->active || c.prims[h->prims]) return no_fn(d, "counter query open");
        c.prims[h->prims] = h, h->active = true;
        return true;
    }
    if (h->stamp) {
        if (h->active || !h->pend.reserve(h->pend.size() + 1)) return no_fn(d, "query report slot");
        return h->active = true;
    }
    if (h->active || !h->pend.reserve(h->pend.size() + (h->timer ? 2 : 1)) || !q_slot_alloc(d, c, h->open, fence_done))
        return no_fn(d, "query report slot");
    flush_fn(d);
    if (h->timer) {
        if (!emit_time(d, h->open)) return (void)c.qfree.push(h->open.vram), no_fn(d, "push buffer");
        return h->active = true;
    }
    if (!emit_reset(d)) return (void)c.qfree.push(h->open.vram), no_fn(d, "push buffer");
    return h->active = true;
}

template <class Device, class PipeCtx, class FenceDone, class FenceEmit, class FlushFn, class EmitTime, class EmitSamplesEnd>
inline bool q_end(Device& d, PipeCtx& c, gpu::pipe::Query* q, HwQuery*& cs_slot, FenceDone&& fence_done,
                  FenceEmit&& fence_emit, FlushFn&& flush_fn, EmitTime&& emit_time, EmitSamplesEnd&& emit_samples_end) {
    HwQuery* h = hwq(q);
    if (!h->active) return false;
    if (h->fence) return h->seq = fence_emit(d), h->active = false, true;
    if (h->cpu) {
        if (h->cs && cs_slot == h) cs_slot = nullptr;
        return h->active = false, true;
    }
    if (h->prims >= 0) return c.prims[h->prims] = nullptr, h->active = false, true;
    flush_fn(d);
    if (h->stamp) {
        QSlot at{};
        if (!q_slot_alloc(d, c, at, fence_done)) return false;
        if (!emit_time(d, at)) return (void)c.qfree.push(at.vram), false;
        h->active = false;
        for (const QSlot& o : h->pend) (void)c.qorphans.push(o); // only the last timestamp counts
        h->pend.clear(), (void)h->pend.push(at);                 // reserved at begin
        return true;
    }
    if (h->timer) {
        QSlot end{};
        if (!q_slot_alloc(d, c, end, fence_done)) return false;
        if (!emit_time(d, end)) return (void)c.qfree.push(end.vram), false;
        h->active = false;
        (void)h->pend.push(h->open), (void)h->pend.push(end); // reserved at begin
        return true;
    }
    if (!emit_samples_end(d, c, h->open)) return false;
    h->active = false;
    (void)h->pend.push(h->open); // reserved at begin
    return true;
}

template <class Device, class PipeCtx, class FenceDone, class FenceEmit, class FenceWait, class PushKick>
inline QueryState q_result(Device& d, PipeCtx& c, gpu::pipe::Query* q, bool wait, uint64_t& value,
                           FenceDone&& fence_done, FenceEmit&& fence_emit, FenceWait&& fence_wait, PushKick&& push_kick) {
    HwQuery* h = hwq(q);
    if (h->cpu) return value = h->total, QueryState::kReady;
    if (h->fence) {
        if (h->seq && !fence_done(d, h->seq)) {
            if (!wait) return push_kick(d), QueryState::kPending;
            if (!fence_wait(d, h->seq)) return QueryState::kLost;
        }
        return value = 0, QueryState::kReady;
    }
    auto collect = [&] {
        uint32_t n, m;
        const bool pairs = h->timer || h->prims >= 0;
        for (size_t i = 0; pairs && i + 1 < h->pend.size();) {
            if (!q_report_done(d, h->pend[i], n, fence_done) || !q_report_done(d, h->pend[i + 1], m, fence_done)) {
                i += 2;
                continue;
            }
            if (h->timer) h->total += q_report_time(d, h->pend[i + 1]) - q_report_time(d, h->pend[i]);
            else h->total += q_report_count(d, h->pend[i + 1]) - q_report_count(d, h->pend[i]);
            (void)c.qfree.push(h->pend[i].vram), (void)c.qfree.push(h->pend[i + 1].vram);
            // the last pair moves into the gap, keeping begin and end adjacent
            const size_t last = h->pend.size() - 2;
            h->pend[i] = h->pend[last], h->pend[i + 1] = h->pend[last + 1];
            h->pend.pop(), h->pend.pop();
        }
        for (size_t i = 0; !pairs && i < h->pend.size();) {
            if (!q_report_done(d, h->pend[i], n, fence_done)) {
                ++i;
                continue;
            }
            if (h->stamp) h->total = q_report_time(d, h->pend[i]);
            else h->total += n;
            (void)c.qfree.push(h->pend[i].vram);
            h->pend[i] = h->pend.back();
            h->pend.pop();
        }
        return h->pend.empty();
    };
    if (!collect()) {
        if (d.chan.lost) return QueryState::kLost; // the reports will not come
        if (!wait && h->prims >= 0 && !h->pend.empty() && !fence_done(d, h->pend.back().seq) &&
            d.chan.seq < h->pend.back().seq)
            (void)fence_emit(d); // the reports' fence
        if (!wait) return push_kick(d), QueryState::kPending;
        if (!fence_wait(d, fence_emit(d))) return QueryState::kLost;
        if (!wait_working(d.mmio, d.sys, 2000 * kMsec, collect))
            return d.fail("pipe: query report timeout"), QueryState::kLost;
    }
    value = h->total;
    return QueryState::kReady;
}

} // namespace fb::nv
