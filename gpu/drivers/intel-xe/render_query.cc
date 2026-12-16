// Intel Xe (DG1) occlusion queries: PS_DEPTH_COUNT snapshots around the counted draws
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Only draws with 3DSTATE_WM StatisticsEnable advance the counter, so shadow copies and clears never count.
// The first counted draw of an interval stores the begin value in its own batch and every counted draw stores
// the end value, which makes begin and end free of GPU work; the last draw's seqno completes the interval.

#include "render.h"
#include "core/mem.h"

namespace fb::xe {

namespace {

namespace P = gpu::pipe;

constexpr uint64_t kSlotBytes = 16; // begin and end counter values

XeQuery* xq(P::Query* q) { return reinterpret_cast<XeQuery*>(q); }

// A slot may be reused while older batches still write it: the engine runs in order and its new values come last.
bool slot_alloc(Device& d, QuerySlot& s) {
    Render& r = *d.r3d;
    if (r.qfree.empty()) {
        Mem m = lmem_alloc(d, kPage, kPage, true);
        if (!m) return false;
        if (!ggtt_map(d, m) || !r.qfree.reserve(kPage / kSlotBytes)) return lmem_free(d, m), false;
        for (uint64_t off = kPage; off; off -= kSlotBytes)
            (void)r.qfree.push({m.gtt + off - kSlotBytes, m.lmem + off - kSlotBytes, 0});
    }
    s = r.qfree.back();
    r.qfree.pop();
    return true;
}

uint64_t slot_count(const Device& d, const QuerySlot& s) {
    const auto* p = reinterpret_cast<volatile uint32_t*>(cpu_ptr(d, s.lmem));
    const uint64_t a = uint64_t{abi::le32_to_cpu(p[1])} << 32 | abi::le32_to_cpu(p[0]);
    const uint64_t b = uint64_t{abi::le32_to_cpu(p[3])} << 32 | abi::le32_to_cpu(p[2]);
    return b - a;
}

P::Query* create_hook(FbDev*, abi::PipeQueryType type) {
    if (type != abi::PipeQueryType::kSamplesPassed) return nullptr;
    return reinterpret_cast<P::Query*>(gpu::make<XeQuery>());
}

void destroy_hook(FbDev* self, P::Query* q) {
    XeQuery* h = xq(q);
    if (!h) return;
    Render* r = dev(self).r3d;
    for (const QuerySlot& s : h->pend) (void)r->qfree.push(s);
    if (h->active) (void)r->qfree.push(h->open);
    if (r->query == h) r->query = nullptr;
    gpu::destroy(h);
}

bool begin_hook(FbDev* self, P::Query* q) {
    Device& d = dev(self);
    XeQuery* h = xq(q);
    if (h->active || d.r3d->query || !h->pend.reserve(h->pend.size() + 1) || !slot_alloc(d, h->open)) return false;
    h->active = true, h->counted = false;
    d.r3d->query = h;
    return true;
}

bool end_hook(FbDev* self, P::Query* q) {
    Render& r = *dev(self).r3d;
    XeQuery* h = xq(q);
    if (!h->active) return false;
    if (h->counted) (void)h->pend.push(h->open); // reserved at begin
    else (void)r.qfree.push(h->open);
    h->active = false, r.query = nullptr;
    if (dev(self).rcs) h->end_seqno = request_seqno(*dev(self).rcs);
    return true;
}

bool result_hook(FbDev* self, P::Query* q, bool wait, uint64_t& value) {
    Device& d = dev(self);
    XeQuery* h = xq(q);
    if (!seqno_passed(*d.rcs, h->end_seqno) && (!wait || !engine_wait(*d.rcs, h->end_seqno))) return false;
    for (size_t i = 0; i < h->pend.size();) {
        const QuerySlot s = h->pend[i];
        if (!seqno_passed(*d.rcs, s.seqno) && (!wait || !engine_wait(*d.rcs, s.seqno))) {
            if (wait) return false;
            ++i;
            continue;
        }
        h->total += slot_count(d, s);
        (void)d.r3d->qfree.push(s);
        h->pend[i] = h->pend.back();
        h->pend.pop();
    }
    if (!h->pend.empty()) return false;
    value = h->total;
    return true;
}

} // namespace

void query_hook(Device& d) {
    FbDev& b = d.base;
    b.pipe_query_create = create_hook;
    b.pipe_query_destroy = destroy_hook;
    b.pipe_query_begin = begin_hook;
    b.pipe_query_end = end_hook;
    b.pipe_query_result = result_hook;
}

} // namespace fb::xe
