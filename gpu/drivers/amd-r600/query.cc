// AMD R600/R700: occlusion, primitive and fence queries, the write positions of stream buffers
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "common/mem.h"
#include "r600_internal.h"

namespace fb::r600 {

using namespace reg;
namespace P = gpu::pipe;
using QT = abi::PipeQueryType;

namespace {

constexpr uint64_t kQPageBytes = 4096;
// Ranges of stream buffers whose position is kept; GL moves the range of every draw, the least recently drawn go
constexpr uint32_t kSoPosKeep = 64;

R600Dev* qdev(FbDev* self) { return reinterpret_cast<R600Dev*>(self); }

struct R600Query {
    QT type = QT::kFence;
    bool active = false;
    uint64_t open = 0;  // slot of the open interval
    uint32_t fence = 0; // kFence: the fence of the end
    gpu::Vec<QSlot> pend;
    uint64_t total = 0;
};
R600Query* rq(P::Query* q) { return reinterpret_cast<R600Query*>(q); }

// SAMPLE_STREAMOUTSTATS (R6xx registers VGT_EVENT_INITIATOR): PrimitiveStorageNeeded then NumPrimitivesWritten of
// stream 0, 64 bits each, bit 63 set once written (UNVERIFIED layout: Mesa r600_query.c:1190)
void emit_streamstats(Commands& c, uint64_t off) {
    const uint64_t at = mc(&c.d, off);
    c.packet(kPm4EventWrite, 3);
    c.emit(kEventSampleStreamoutStats | 3u << 8);
    c.emit(static_cast<uint32_t>(at));
    c.emit(static_cast<uint32_t>(at >> 32) & 0xff);
}

// ZPASS_DONE (R6xx registers VGT_EVENT_INITIATOR; EVENT_WRITE with a quadword address, 3D guide 5.3.4.7): each
// render backend writes its 64-bit count, bit 63 set, 16 bytes apart (UNVERIFIED layout: Mesa r600_query.c:1164)
void emit_zpass(Commands& c, uint64_t off) {
    const uint64_t at = mc(&c.d, off);
    c.packet(kPm4EventWrite, 3);
    c.emit(kEventZpassDone | 1u << 8);
    c.emit(static_cast<uint32_t>(at));
    c.emit(static_cast<uint32_t>(at >> 32) & 0xff);
}

P::Query* query_create(FbDev* self, abi::PipeQueryType type, uint32_t stream) {
    if ((type != QT::kPrimsGenerated && type != QT::kPrimsWritten && type != QT::kSamplesPassed && type != QT::kFence) ||
        stream)
        return pipe_decline(*self, "query type", static_cast<uint32_t>(type)), nullptr;
    R600Query* q = usr::make<R600Query>();
    if (q) q->type = type;
    return reinterpret_cast<P::Query*>(q);
}

bool query_begin(FbDev* self, P::Query* hq) {
    R600Dev* d = qdev(self);
    R600Query* q = rq(hq);
    if (!d->ready || q->active || !q->pend.reserve(q->pend.size() + 1)) return false;
    if (q->type == QT::kFence) return q->active = true;
    if (!slot_alloc(d, q->open)) return pipe_decline(*self, "query memory");
    Commands c(*d);
    if (q->type == QT::kSamplesPassed) {
        // fused backends write nothing: their pairs stay without the valid bit
        for (uint32_t k = 0; k < kQSlotBytes / 4; ++k) reinterpret_cast<volatile uint32_t*>(d->vram + q->open)[k] = 0;
        emit_zpass(c, q->open);
    } else {
        emit_streamstats(c, q->open);
    }
    if (!c.post()) return d->qfree.push(q->open), false;
    return q->active = true;
}

bool query_end(FbDev* self, P::Query* hq) {
    R600Dev* d = qdev(self);
    R600Query* q = rq(hq);
    if (!q->active || !d->ready) return false;
    Commands c(*d);
    if (q->type == QT::kSamplesPassed) emit_zpass(c, q->open + 8);
    else if (q->type != QT::kFence) emit_streamstats(c, q->open + 16);
    const uint32_t seq = c.fence();
    if (!seq) return false;
    q->active = false;
    if (q->type == QT::kFence) q->fence = seq;
    else (void)q->pend.push({q->open, seq}); // reserved at begin
    return true;
}

void query_destroy(FbDev* self, P::Query* hq) {
    R600Dev* d = qdev(self);
    R600Query* q = rq(hq);
    if (!q) return;
    if (q->active && q->type != QT::kFence && !query_end(self, hq)) slot_orphan(d, q->open, next_seq(d));
    for (const QSlot& s : q->pend) slot_orphan(d, s.off, s.seq);
    usr::destroy(q);
}

QueryState query_result(FbDev* self, P::Query* hq, bool wait, uint64_t& value) {
    R600Dev* d = qdev(self);
    R600Query* q = rq(hq);
    auto collect = [&] {
        if (q->type == QT::kFence) return !q->fence || fence_passed(d, q->fence);
        hdp_flush(d);
        const uint32_t w = q->type == QT::kPrimsWritten ? 2 : 0;
        for (uint32_t i = 0; i < q->pend.size();) {
            const QSlot s = q->pend[i];
            if (!fence_passed(d, s.seq)) {
                ++i;
                continue;
            }
            auto* p = reinterpret_cast<volatile uint32_t*>(d->vram + s.off);
            auto u64 = [&](uint32_t k) { return abi::le32_to_cpu(p[k]) | uint64_t{abi::le32_to_cpu(p[k + 1])} << 32; };
            auto add = [&](uint64_t b, uint64_t e) {
                if (b >> 63 && e >> 63) q->total += (e - b) & ~(uint64_t{1} << 63);
            };
            if (q->type != QT::kSamplesPassed) add(u64(w), u64(w + 4));
            else
                for (uint32_t k = 0; k < config(d->family).backends; ++k) add(u64(4 * k), u64(4 * k + 2));
            (void)d->qfree.push(s.off);
            q->pend[i] = q->pend.back();
            q->pend.pop();
        }
        return q->pend.empty();
    };
    if (!d->ready) return QueryState::kLost;
    if (!collect()) {
        if (!wait) return QueryState::kPending;
        uint32_t last = q->fence;
        for (const QSlot& s : q->pend)
            if (static_cast<int32_t>(s.seq - last) > 0 || !last) last = s.seq;
        if (!fence_wait(d, last) || !collect()) return QueryState::kLost;
    }
    value = q->total;
    return QueryState::kReady;
}

} // namespace

uint32_t next_seq(const R600Dev* d) { return d->seq + 1 ? d->seq + 1 : 1; }

bool slot_alloc(R600Dev* d, uint64_t& off) {
    for (uint32_t i = 0; i < d->qorphans.size();) {
        if (d->ready && !fence_passed(d, d->qorphans[i].seq)) {
            ++i;
            continue;
        }
        if (!d->qfree.push(d->qorphans[i].off)) return false;
        d->qorphans[i] = d->qorphans.back();
        d->qorphans.pop();
    }
    if (d->qfree.empty()) {
        uint64_t page;
        if (!d->qfree.reserve(kQPageBytes / kQSlotBytes) || !d->qpages.reserve(d->qpages.size() + 1)) return false;
        if (!d->base.vram_take || !d->base.vram_take(&d->base, kQPageBytes, 256, page)) return false;
        (void)d->qpages.push(page);
        for (uint64_t k = kQPageBytes; k; k -= kQSlotBytes) (void)d->qfree.push(page + k - kQSlotBytes);
    }
    off = d->qfree.back();
    d->qfree.pop();
    return true;
}

void slot_orphan(R600Dev* d, uint64_t off, uint32_t seq) {
    if (!d->qorphans.push({off, seq})) {
        (void)fence_wait(d, seq);
        (void)d->qfree.push(off);
    }
}

bool so_position(R600Dev* d, uint64_t start, uint64_t end, bool append, uint64_t& slot) {
    int64_t keep = -1;
    const uint32_t use = ++d->so_serial;
    for (uint32_t i = 0; i < d->so_pos.size();) {
        SoPos& p = d->so_pos[i];
        if (append && p.start == start) return p.use = use, slot = p.slot, true;
        if (append || !(p.start < end && start < p.end)) {
            ++i;
            continue;
        }
        if (keep < 0) {
            p.start = start, p.end = end, p.use = use, keep = i++;
            continue;
        }
        // the GPU may still store there: free after the fence following this draw
        slot_orphan(d, p.slot, next_seq(d));
        p = d->so_pos.back();
        d->so_pos.pop();
    }
    if (keep >= 0) return slot = d->so_pos[static_cast<uint32_t>(keep)].slot, true;
    if (append) return pipe_decline(d->base, "draw: stream output appended to nothing");
    if (d->so_pos.size() >= kSoPosKeep) {
        uint32_t old = 0;
        for (uint32_t i = 1; i < d->so_pos.size(); ++i)
            if (static_cast<int32_t>(d->so_pos[i].use - d->so_pos[old].use) < 0) old = i;
        slot_orphan(d, d->so_pos[old].slot, next_seq(d));
        d->so_pos[old] = d->so_pos.back();
        d->so_pos.pop();
    }
    SoPos p;
    p.start = start, p.end = end, p.use = use;
    if (!slot_alloc(d, p.slot)) return pipe_decline(d->base, "draw: stream output position");
    if (!d->so_pos.push(p)) return d->qfree.push(p.slot), pipe_decline(d->base, "draw: stream output position");
    slot = p.slot;
    return true;
}

// The VGT writes its buffer offsets back and the CP waits for them (UNVERIFIED: no R6xx document describes
// CP_STRMOUT_CNTL; Mesa r600_streamout.c:135; SO_VGTSTREAMOUT_FLUSH and WAIT_REG_MEM are documented)
void emit_so_flush(Commands& c) {
    c.set(kCpStrmoutCntl, 0u);
    c.packet(kPm4EventWrite, 1);
    c.emit(kEventSoVgtStreamoutFlush);
    c.packet(kPm4WaitRegMem, 6);
    c.emit(3u); // equal, register
    c.emit(kCpStrmoutCntl >> 2);
    c.emit(0u);
    c.emit(1u); // OFFSET_UPDATE_DONE
    c.emit(1u);
    c.emit(4u); // poll interval
}

void init_query(R600Dev* d) {
    FbDev& b = d->base;
    b.pipe_query_create = query_create, b.pipe_query_destroy = query_destroy, b.pipe_query_begin = query_begin;
    b.pipe_query_end = query_end, b.pipe_query_result = query_result;
}

} // namespace fb::r600
