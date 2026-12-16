// Intel Gen6 to Gen7.5 ring buffer engines: start, commands, fences and recovery
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "gen6.h"
#include "regs.h"

namespace fb::gen6 {

namespace {

constexpr uint32_t kRingBytes = 128 * 1024;
constexpr uint32_t kHwsSeqno = 0x40 * 4;  // offset in the status page (I915_GEM_HWS_SEQNO)
constexpr uint32_t kHwsScratch = kHwsSeqno + 0x40; // written, never read
constexpr uint32_t kGap = 128;            // between tail and head
constexpr uint32_t kHangUs = 2000000;
constexpr uint32_t kFenceRepeats = 32;    // Gen7 may announce a flush before its write landed (GEN7_XCS_WA)
constexpr uint32_t kFenceDwords = 3 + kFenceRepeats * 3 + 4 + 1;
constexpr uint32_t kInvalidateDwords = 2 * kPipeControlDwords;

uint32_t rd(const Engine& e, uint32_t r) { return e.d->rd(e.base + r); }
void wr(const Engine& e, uint32_t r, uint32_t v) { e.d->wr(e.base + r, v); }

uint32_t hws_seqno(const Engine& e) {
    return abi::le32_to_cpu(*reinterpret_cast<volatile uint32_t*>(e.hws.cpu + kHwsSeqno));
}

void dump(const Engine& e) {
    Device& d = *e.d;
    d.log(e.name, ~0ull, ": locked up");
    d.log("  head ", rd(e, reg::kRingHead), " tail ", rd(e, reg::kRingTail));
    d.log("  ctl ", rd(e, reg::kRingCtl), " acthd ", rd(e, reg::kActhd));
    d.log("  ipehr ", rd(e, reg::kIpehr), " ipeir ", rd(e, reg::kIpeir));
    d.log("  instdone ", rd(e, reg::kInstdone), " eir ", rd(e, reg::kEir));
    d.log("  fence ", hws_seqno(e), " of ", e.seqno);
}

// xcs_resume(): an empty, disabled ring first, then the status page, then the ring.
bool ring_start(Engine& e) {
    Device& d = *e.d;
    wr(e, reg::kRingHead, rd(e, reg::kRingTail));
    (void)rd(e, reg::kRingHead);
    wr(e, reg::kRingCtl, 0);
    (void)rd(e, reg::kRingCtl);
    wr(e, reg::kRingHead, 0);
    wr(e, reg::kRingTail, 0);
    if (rd(e, reg::kRingHead) & reg::kHeadAddr) return d.fail("ring: does not stop");

    d.wr(e.hws_pga, static_cast<uint32_t>(e.hws.gtt));
    (void)d.rd(e.hws_pga);
    wr(e, reg::kHwstam, ~0u);
    wr(e, reg::kImr, ~0u);
    wr(e, reg::kInstpm, intel::masked_en(reg::kTlbInvalidate | reg::kSyncFlush));
    if (!d.wait(e.base + reg::kInstpm, reg::kSyncFlush, 0, 2000)) d.log(e.name, ~0ull, ": TLB flush timed out");

    wr(e, reg::kRingStart, static_cast<uint32_t>(e.ring.gtt));
    if (!d.wait_for([&] {
            wr(e, reg::kRingHead, 0);
            return rd(e, reg::kRingHead) == 0;
        }, 50000)) return d.fail("ring: head does not reset");
    wr(e, reg::kRingTail, 0);
    wr(e, reg::kRingCtl, (static_cast<uint32_t>(e.ring.size) - kPage) | reg::kRingValid);
    if (!d.wait(e.base + reg::kRingCtl, reg::kRingValid, reg::kRingValid, 5000)) return d.fail("ring: does not start");
    wr(e, reg::kMiMode, intel::masked_dis(reg::kStopRing));
    e.tail = 0;
    e.space = static_cast<uint32_t>(e.ring.size) - kGap;
    e.dirty = false;
    return true;
}

// The work in the ring is lost; its fences count as reached.
bool recover(Engine& e) {
    Device& d = *e.d;
    if (!e.ok) return false; // again during the restart
    dump(e);
    e.ok = false;
    d.wr(reg::kGdrst, e.reset);
    if (!d.wait(reg::kGdrst, e.reset, 0, 5000)) return d.fail("ring: engine reset timed out");
    *reinterpret_cast<volatile uint32_t*>(e.hws.cpu + kHwsSeqno) = abi::cpu_to_le32(e.seqno);
    e.ok = ring_start(e) && (!e.setup || e.setup(d));
    d.log(e.name, ~0ull, e.ok ? ": restarted" : ": disabled");
    return false;
}

// Nothing the caches hold from before may be used. The stall before it ends earlier work (gen7_emit_flush_rcs).
void emit_invalidate(Engine& e) {
    const auto scratch = static_cast<uint32_t>(e.hws.gtt) + kHwsScratch;
    pipe_control(e, reg::kPcCsStall | reg::kPcScoreboardStall);
    pipe_control(e, reg::kPcCsStall | reg::kPcTlbInvalidate | reg::kPcInvalidate | reg::kPcMediaClear | reg::kPcWrite | reg::kPcGtt, scratch);
    e.stale_tlb = false;
}

void emit_fence(Engine& e) {
    const bool gen7 = e.d->gen7();
    ++e.seqno;
    if (e.render) {
        pipe_control(e, reg::kPcCsStall | reg::kPcFlush | reg::kPcWrite | reg::kPcGtt, static_cast<uint32_t>(e.hws.gtt) + kHwsSeqno, e.seqno);
        return;
    }
    ring_emit(e, reg::kMiFlushDw | reg::kFlushInvalidateTlb | reg::kFlushStoreDw | reg::kFlushStoreIndex);
    ring_emit(e, kHwsSeqno | reg::kFlushUseGtt);
    ring_emit(e, e.seqno);
    for (uint32_t i = 0; i < kFenceRepeats; ++i) {
        ring_emit(e, gen7 ? reg::kMiStoreDwordIndex : reg::kMiNoop);
        ring_emit(e, gen7 ? kHwsSeqno : reg::kMiNoop);
        ring_emit(e, gen7 ? e.seqno : reg::kMiNoop);
    }
    ring_emit(e, reg::kMiFlushDw);
    ring_emit(e, 0);
    ring_emit(e, 0);
}

bool make_space(Engine& e, uint32_t bytes) {
    auto free = [&] {
        const uint32_t head = rd(e, reg::kRingHead) & reg::kHeadAddr;
        e.space = (head - e.tail - kGap) & (static_cast<uint32_t>(e.ring.size) - 1);
        return e.space >= bytes;
    };
    if (e.space >= bytes || free()) return true;
    return e.d->wait_for(free, kHangUs) || recover(e);
}

} // namespace

void ring_emit(Engine& e, uint32_t v) {
    *reinterpret_cast<volatile uint32_t*>(e.ring.cpu + e.tail) = abi::cpu_to_le32(v);
    e.tail = (e.tail + 4) & (static_cast<uint32_t>(e.ring.size) - 1);
    e.space -= 4;
}

bool ring_begin(Engine& e, uint32_t dwords) {
    if (!e.ok) return false;
    // Commands do not cross the end; room for the fence remains, and for the padding to 8 bytes.
    const uint32_t bytes = (dwords + kInvalidateDwords + kFenceDwords + 2u) * 4u;
    const uint32_t size = static_cast<uint32_t>(e.ring.size), left = size - e.tail;
    if (bytes >= size / 2 || !make_space(e, left < bytes ? left + bytes : bytes)) return false;
    if (e.tail && left < bytes) while (e.tail) ring_emit(e, reg::kMiNoop);
    if (e.stale_tlb && e.render) {
        emit_invalidate(e);
    } else if (e.stale_tlb) {
        ring_emit(e, reg::kMiFlushDw | reg::kFlushInvalidateTlb | reg::kFlushStoreDw | reg::kFlushStoreIndex);
        ring_emit(e, kHwsScratch | reg::kFlushUseGtt);
        ring_emit(e, 0);
        ring_emit(e, reg::kMiNoop);
        e.stale_tlb = false;
    }
    return true;
}

void ring_submit(Engine& e) {
    if (e.tail & 4) ring_emit(e, reg::kMiNoop);
    wmb();
    wr(e, reg::kRingTail, e.tail);
    e.dirty = true;
}

bool seqno_passed(const Engine& e, uint32_t seqno) { return static_cast<int32_t>(hws_seqno(e) - seqno) >= 0; }

bool engine_wait(Engine& e, uint32_t seqno) {
    if (!e.ok) return false;
    if (static_cast<int32_t>(seqno - e.seqno) > 0 && e.dirty) {
        if (!ring_begin(e, 0)) return false;
        emit_fence(e);
        ring_submit(e);
        e.dirty = false;
    }
    // The limit applies to one batch: it starts again whenever a fence is reached.
    for (uint32_t last;;) {
        last = hws_seqno(e);
        if (e.d->wait_for([&] { return seqno_passed(e, seqno); }, kHangUs)) return true;
        if (hws_seqno(e) == last) return recover(e);
    }
}

bool engine_idle(Engine& e) { return engine_wait(e, request_seqno(e)); }

bool request_batch(Engine& e, uint64_t gtt) {
    if (!ring_begin(e, 2)) return false;
    emit_invalidate(e);
    ring_emit(e, reg::kMiBatchBufferStart);
    ring_emit(e, static_cast<uint32_t>(gtt));
    emit_fence(e);
    ring_submit(e);
    e.dirty = false;
    return true;
}

bool engine_start(Device& d, Engine& e) {
    e.d = &d;
    if (!sysmem_alloc(d, e.ring, kRingBytes) || !sysmem_alloc(d, e.hws, kPage)) return d.fail("ring: out of memory");
    e.ok = ring_start(e);
    return e.ok && (!e.setup || e.setup(d)) && engine_idle(e);
}

} // namespace fb::gen6
