// Intel Xe (DG1) queries: PS_DEPTH_COUNT snapshots around the counted draws, timestamps for elapsed time
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Primitive counts work the same way with the clipper and stream output counters of the command streamer.
// Only draws with 3DSTATE_WM StatisticsEnable advance the counter, so shadow copies and clears never count.
// The first counted draw of an interval stores the begin value in its own batch and every counted draw stores
// the end value, which makes begin and end free of GPU work; the last draw's seqno completes the interval.

#include "render.h"
#include "regs.h"
#include "core/mem.h"

namespace fb::xe {

namespace {

namespace P = gpu::pipe;

constexpr uint64_t kSlotBytes = 16; // begin and end counter values

XeQuery* xq(P::Query* q) { return reinterpret_cast<XeQuery*>(q); }

} // namespace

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

namespace {

uint64_t slot_value(const Device& d, uint64_t lmem) {
    const auto* p = reinterpret_cast<volatile uint32_t*>(cpu_ptr(d, lmem));
    return uint64_t{abi::le32_to_cpu(p[1])} << 32 | abi::le32_to_cpu(p[0]);
}
uint64_t slot_end(const Device& d, const QuerySlot& s) { return slot_value(d, s.lmem + 8); }
uint64_t slot_count(const Device& d, const QuerySlot& s) { return slot_end(d, s) - slot_value(d, s.lmem); }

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
constexpr uint64_t kTimeMask = (uint64_t{1} << 36) - 1;

uint64_t ticks_ns(uint64_t ticks, uint32_t hz) {
    uint32_t part;
    const uint64_t s = abi::divmod_u64_u32(ticks, hz, &part);
    return s * 1000000000u + abi::divmod_u64_u32(uint64_t{part} * 1000000000u, hz);
}

bool clock_init(Render& r, Device& d) { return r.clock_hz || (r.clock_hz = timestamp_hz(d)); }

// The 64-bit value with the low 36 bits of raw that is nearest to near
uint64_t extend(uint64_t raw, uint64_t near) {
    const uint64_t ahead = (raw - near) & kTimeMask;
    if (ahead <= kTimeMask / 2) return near + ahead;
    const uint64_t back = kTimeMask + 1 - ahead;
    return near >= back ? near - back : near + ahead;
}

// Current timestamp; the CPU clock tells how often the 36 bits wrapped since the last one, which takes an hour
uint64_t ticks_now(Device& d) {
    Render& r = *d.r3d;
    uint32_t hi = 0, lo = 0;
    {
        FwGuard fw(d, fw_domains_for(reg::kRcsTimestamp));
        if (!fw.ok()) return r.clock_ticks;
        do hi = d.rd(reg::kRcsTimestamp + 4), lo = d.rd(reg::kRcsTimestamp);
        while (hi != d.rd(reg::kRcsTimestamp + 4));
    }
    const uint64_t raw = (uint64_t{hi} << 32 | lo) & kTimeMask, us = d.sys.now_us();
    uint32_t part;
    const uint64_t s = abi::divmod_u64_u32(us - r.clock_cpu_us, 1000000u, &part);
    const uint64_t passed = s * r.clock_hz + abi::divmod_u64_u32(uint64_t{part} * r.clock_hz, 1000000u);
    r.clock_ticks = r.clock_ticks ? extend(raw, r.clock_ticks + passed) : raw;
    r.clock_cpu_us = us;
    return r.clock_ticks;
}

uint64_t timestamp_hook(FbDev* self) {
    Device& d = dev(self);
    return d.r3d && clock_init(*d.r3d, d) ? ticks_ns(ticks_now(d), d.r3d->clock_hz) : 0;
}

bool store_time(Device& d, uint64_t addr) {
    Batch b;
    timestamp(b, addr);
    return render_submit(d, b);
}

P::Query* create_hook(FbDev* self, abi::PipeQueryType type) {
    const bool stamp = type == abi::PipeQueryType::kTimestamp, timer = stamp || type == abi::PipeQueryType::kTimeElapsed;
    Device& d = dev(self);
    const bool fence = type == abi::PipeQueryType::kFence;
    const CountKind kind = type == abi::PipeQueryType::kSamplesPassed     ? kCountSamples
                           : type == abi::PipeQueryType::kPrimsGenerated ? kCountGenerated
                           : type == abi::PipeQueryType::kPrimsWritten   ? kCountWritten
                                                                         : kCountKinds;
    if (!d.r3d || (!timer && !fence && kind == kCountKinds)) return nullptr;
    if (timer && !clock_init(*d.r3d, d)) return nullptr;
    XeQuery* h = gpu::make<XeQuery>();
    if (h) h->timer = timer, h->fence = fence, h->stamp = stamp, h->kind = static_cast<uint8_t>(kind);
    return reinterpret_cast<P::Query*>(h);
}

void destroy_hook(FbDev* self, P::Query* q) {
    XeQuery* h = xq(q);
    if (!h) return;
    Render* r = dev(self).r3d;
    for (const QuerySlot& s : h->pend) (void)r->qfree.push(s);
    if (h->active && !h->fence) (void)r->qfree.push(h->open);
    if (h->kind < kCountKinds && r->query[h->kind] == h) r->query[h->kind] = nullptr;
    gpu::destroy(h);
}

bool begin_hook(FbDev* self, P::Query* q) {
    Device& d = dev(self);
    XeQuery* h = xq(q);
    if (h->fence) return !h->active && (h->active = true);
    if (h->active || (!h->timer && d.r3d->query[h->kind]) || !h->pend.reserve(h->pend.size() + 1) || !slot_alloc(d, h->open)) return false;
    if (h->timer && !h->stamp && !store_time(d, h->open.gtt)) return (void)d.r3d->qfree.push(h->open), false;
    h->active = true, h->counted = h->timer;
    if (!h->timer) d.r3d->query[h->kind] = h;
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
        if (h->stamp) h->expected = ticks_now(dev(self));
        h->counted = store_time(dev(self), h->open.gtt + 8);
        if (h->counted) h->open.seqno = request_seqno(*dev(self).rcs);
    }
    if (h->counted) (void)h->pend.push(h->open); // reserved at begin
    else (void)r.qfree.push(h->open);
    h->active = false;
    if (!h->timer) r.query[h->kind] = nullptr;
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
        if (h->stamp) h->total = ticks_ns(extend(slot_end(d, s) & kTimeMask, h->expected), d.r3d->clock_hz);
        else h->total += h->timer ? ticks_ns(slot_count(d, s) & kTimeMask, d.r3d->clock_hz) : slot_count(d, s);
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
    b.pipe_timestamp = timestamp_hook;
}

} // namespace fb::xe
