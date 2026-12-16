// Intel Xe (DG1) queries: PS_DEPTH_COUNT snapshots around the counted draws, timestamps for elapsed time
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Only draws with 3DSTATE_WM StatisticsEnable advance the counter, so shadow copies and clears never count.
// The first counted draw of an interval stores the begin value in its own batch and every counted draw stores
// the end value, which makes begin and end free of GPU work; the last draw's seqno completes the interval.

#include "render.h"
#include "regs.h"
#include "core/mem.h"
#include "abi/syscall.h"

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

uint32_t read_reg(Device& d, uint32_t reg) {
    FwGuard fw(d, fw_domains_for(reg));
    return fw.ok() ? d.rd(reg) : 0;
}

// Frequency of the timestamps: the crystal clock divided by the CTC shift, or the display reference
uint32_t timestamp_hz(Device& d) {
    if (read_reg(d, reg::kCtcMode) & 1) {
        const uint32_t v = read_reg(d, reg::kTimestampOverride);
        return ((v & 0x3ff) + 1) * 1000000 + 1000000 / ((v >> 12 & 0xf) + 1);
    }
    constexpr uint32_t kCrystal[4] = {24000000, 19200000, 38400000, 25000000};
    const uint32_t c = read_reg(d, reg::kRpmConfig0), sel = c >> 3 & 7;
    return sel < 4 ? kCrystal[sel] >> (3 - (c >> 1 & 3)) : 0;
}

// Timestamps have 36 valid bits (TIMESTAMP_BITS in Mesa's iris_query.c)
uint64_t elapsed_ns(uint64_t ticks, uint32_t hz) {
    ticks &= (uint64_t{1} << 36) - 1;
    uint32_t part;
    const uint64_t s = abi::divmod_u64_u32(ticks, hz, &part);
    return s * 1000000000u + abi::divmod_u64_u32(uint64_t{part} * 1000000000u, hz);
}

bool store_time(Device& d, uint64_t addr) {
    Batch b;
    timestamp(b, addr);
    return render_submit(d, b);
}

P::Query* create_hook(FbDev* self, abi::PipeQueryType type) {
    const bool timer = type == abi::PipeQueryType::kTimeElapsed;
    Device& d = dev(self);
    const bool fence = type == abi::PipeQueryType::kFence;
    if (!d.r3d || (!timer && !fence && type != abi::PipeQueryType::kSamplesPassed)) return nullptr;
    if (timer && !d.r3d->clock_hz && !(d.r3d->clock_hz = timestamp_hz(d))) return nullptr;
    XeQuery* h = gpu::make<XeQuery>();
    if (h) h->timer = timer, h->fence = fence;
    return reinterpret_cast<P::Query*>(h);
}

void destroy_hook(FbDev* self, P::Query* q) {
    XeQuery* h = xq(q);
    if (!h) return;
    Render* r = dev(self).r3d;
    for (const QuerySlot& s : h->pend) (void)r->qfree.push(s);
    if (h->active && !h->fence) (void)r->qfree.push(h->open);
    if (r->query == h) r->query = nullptr;
    gpu::destroy(h);
}

bool begin_hook(FbDev* self, P::Query* q) {
    Device& d = dev(self);
    XeQuery* h = xq(q);
    if (h->fence) return !h->active && (h->active = true);
    if (h->active || (!h->timer && d.r3d->query) || !h->pend.reserve(h->pend.size() + 1) || !slot_alloc(d, h->open)) return false;
    if (h->timer && !store_time(d, h->open.gtt)) return (void)d.r3d->qfree.push(h->open), false;
    h->active = true, h->counted = h->timer;
    if (!h->timer) d.r3d->query = h;
    return true;
}

bool end_hook(FbDev* self, P::Query* q) {
    Render& r = *dev(self).r3d;
    XeQuery* h = xq(q);
    if (!h->active) return false;
    if (h->fence) {
        Device& d = dev(self);
        h->active = false;
        if (!d.rcs || !draws_submit(d)) return false;
        h->end_seqno = request_seqno(*d.rcs), h->blt_seqno = d.bcs ? request_seqno(*d.bcs) : 0;
        return true;
    }
    if (h->timer) {
        h->counted = store_time(dev(self), h->open.gtt + 8);
        if (h->counted) h->open.seqno = request_seqno(*dev(self).rcs);
    }
    if (h->counted) (void)h->pend.push(h->open); // reserved at begin
    else (void)r.qfree.push(h->open);
    h->active = false;
    if (r.query == h) r.query = nullptr;
    if (dev(self).rcs) h->end_seqno = request_seqno(*dev(self).rcs);
    return true;
}

bool result_hook(FbDev* self, P::Query* q, bool wait, uint64_t& value) {
    Device& d = dev(self);
    XeQuery* h = xq(q);
    if (!seqno_passed(*d.rcs, h->end_seqno) && (!wait || !engine_wait(*d.rcs, h->end_seqno))) return false;
    if (h->fence && d.bcs && !seqno_passed(*d.bcs, h->blt_seqno) && (!wait || !engine_wait(*d.bcs, h->blt_seqno))) return false;
    for (size_t i = 0; i < h->pend.size();) {
        const QuerySlot s = h->pend[i];
        if (!seqno_passed(*d.rcs, s.seqno) && (!wait || !engine_wait(*d.rcs, s.seqno))) {
            if (wait) return false;
            ++i;
            continue;
        }
        h->total += h->timer ? elapsed_ns(slot_count(d, s), d.r3d->clock_hz) : slot_count(d, s);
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
