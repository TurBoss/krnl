// Broadcom V3D queries: occlusion counters of the tile buffer, fences
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/bcm-v3d/query.h"
#include "core/mem.h"
#include "drivers/bcm-v3d/pipe.h"

// Occlusion counters after Mesa src/gallium/drivers/v3d/v3d_query_pipe.c: the TLB loads a 4-byte counter, adds the
// samples that passed and stores it; counters come in groups of 16, each group 1024-byte aligned.
namespace fb::v3d {

namespace P = gpu::pipe;

namespace {

constexpr uint32_t kGroupBytes = 1024, kPerGroup = 16;
constexpr uint32_t kSlotsPerPage = pte::kPage / kGroupBytes * kPerGroup;
constexpr uint64_t kWaitUs = 30000000u;

struct Interval {
    uint32_t slot = 0;
    uint64_t seq = 0; // 0: its draws may still be in the open batch
};

struct QueryObj {
    abi::PipeQueryType type;
    uint64_t total = 0;
    bool open = false;
    uint32_t hangs = 0; // Queue::hangs at the start of the oldest pending interval
    Interval cur;
    gpu::Vec<Interval> pending;
};

uint32_t slot_gpu(uint32_t slot) {
    const Bo& b = g_pipe.oq_pages[slot / kSlotsPerPage];
    const uint32_t i = slot % kSlotsPerPage;
    return b.gpu + i / kPerGroup * kGroupBytes + i % kPerGroup * 4u;
}

volatile uint32_t* slot_cpu(uint32_t slot) {
    const Bo& b = g_pipe.oq_pages[slot / kSlotsPerPage];
    return reinterpret_cast<volatile uint32_t*>(b.cpu + (slot_gpu(slot) - b.gpu));
}

bool take_slot(uint32_t& slot) {
    if (g_pipe.oq_free.empty()) {
        Bo b;
        if (!bo_alloc(*g_pipe.dev, pte::kPage, b)) return false;
        if (!g_pipe.oq_pages.push(b)) return bo_free(*g_pipe.dev, b), false;
        const uint32_t base = static_cast<uint32_t>(g_pipe.oq_pages.size() - 1) * kSlotsPerPage;
        for (uint32_t i = kSlotsPerPage; i-- > 0;)
            if (!g_pipe.oq_free.push(base + i)) return false;
    }
    slot = g_pipe.oq_free.back();
    g_pipe.oq_free.pop();
    return true;
}

QueryObj* obj(P::Query* q) { return reinterpret_cast<QueryObj*>(q); }

P::Query* create(FbDev*, abi::PipeQueryType type, uint32_t stream) {
    if (stream || (type != abi::PipeQueryType::kSamplesPassed && type != abi::PipeQueryType::kFence)) return nullptr;
    QueryObj* o = gpu::make<QueryObj>();
    if (!o) return nullptr;
    o->type = type;
    return reinterpret_cast<P::Query*>(o);
}

// Counters of passed intervals go into the total; false if one is still on the GPU
bool collect(QueryObj& o) {
    Device& d = *g_pipe.dev;
    progress(d, g_pipe.queue);
    uint32_t keep = 0;
    for (uint32_t i = 0; i < o.pending.size(); ++i) {
        Interval& v = o.pending[i];
        if (!v.seq || !passed(g_pipe.queue, v.seq)) {
            o.pending[keep++] = v;
            continue;
        }
        if (o.type == abi::PipeQueryType::kSamplesPassed) {
            dma_rmb();
            o.total += *slot_cpu(v.slot);
            g_pipe.oq_free.push(v.slot);
        }
    }
    o.pending.resize(keep);
    return !keep;
}

void destroy(FbDev* self, P::Query* q) {
    QueryObj* o = obj(q);
    if (!o) return;
    if (o->open) query_end(self, q);
    // Slots still written by queued work stay out of the free list
    if (!collect(*o)) wait_idle_hook(self), collect(*o);
    gpu::destroy(o);
}

bool begin(FbDev*, P::Query* q) {
    QueryObj& o = *obj(q);
    if (o.open) return false;
    if (o.pending.empty()) o.hangs = g_pipe.queue.hangs;
    if (o.type == abi::PipeQueryType::kSamplesPassed) {
        if (!take_slot(o.cur.slot)) return false;
        *slot_cpu(o.cur.slot) = 0;
        g_pipe.oq_addr = slot_gpu(o.cur.slot);
    }
    o.open = true;
    return true;
}

QueryState result(FbDev* self, P::Query* q, bool wait, uint64_t& value) {
    QueryObj& o = *obj(q);
    Device& d = *g_pipe.dev;
    bool open_batch = false;
    for (const Interval& v : o.pending) open_batch |= !v.seq;
    if (open_batch) {
        flush(d);
        for (Interval& v : o.pending)
            if (!v.seq) v.seq = last_seq(g_pipe.queue);
    }
    if (!collect(o)) {
        if (!wait) return QueryState::kPending;
        for (const Interval& v : o.pending)
            if (!fb::v3d::wait(d, g_pipe.queue, v.seq, kWaitUs)) return QueryState::kLost;
        collect(o);
    }
    if (g_pipe.queue.hangs != o.hangs) return QueryState::kLost;
    value = o.type == abi::PipeQueryType::kFence ? 1 : o.total;
    (void)self;
    return QueryState::kReady;
}

} // namespace

bool query_end(FbDev*, P::Query* q) {
    QueryObj& o = *obj(q);
    if (!o.open) return false;
    o.open = false;
    if (o.type == abi::PipeQueryType::kSamplesPassed) g_pipe.oq_addr = 0;
    Interval v = o.cur;
    v.seq = g_pipe.batch.open ? 0 : last_seq(g_pipe.queue);
    return o.pending.push(v);
}

void attach_queries(FbDev& fb) {
    fb.pipe_query_create = create, fb.pipe_query_destroy = destroy, fb.pipe_query_begin = begin;
    fb.pipe_query_end = query_end, fb.pipe_query_result = result;
}

} // namespace fb::v3d
