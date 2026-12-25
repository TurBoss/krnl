// VMware SVGA3D: queries of gpu-srv on the DX context
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "common/mem.h"
#include "core/pipe.h"
#include "drivers/vmware-svga/svga.h"

namespace fb::svga {

namespace P = gpu::pipe;
using QT = abi::PipeQueryType;

namespace {

// T:1293-1311 query types; T:1400-1406 states; D:437-479 the commands
constexpr uint32_t kQtPipelineStats = 3, kQtSoStats = 5, kQtOcclusion64 = 7;
constexpr uint32_t kQsSucceeded = 1, kQsFailed = 2, kQsNew = 3;
constexpr uint32_t kCmdDefineQuery = 1165, kCmdDestroyQuery = 1166, kCmdBindQuery = 1167, kCmdSetQueryOffset = 1168,
                   kCmdBeginQuery = 1169, kCmdEndQuery = 1170, kCmdReadbackQuery = 1171;
// A slot of the result pages: the state, then the result 8-byte aligned (Mesa svga_pipe_query.c:483-484), at most
// the pipeline statistics of T:1346-1358 (inputAssemblyPrimitives at byte 16, geometryShaderPrimitives at 40),
// T:1369-1372 written primitives first
constexpr uint32_t kSlotBytes = 96, kChunkSlots = kPage / kSlotBytes, kTypes = 3;

} // namespace

// A device query and its slot, defined once for its type and reused once its result is in
struct DevQuery {
    uint32_t qid = kInvalidId, slot = 0; // slot: chunk * kChunkSlots + index
    uint64_t fence = 0;                  // of the command buffer of its end
    uint32_t type = 0;                   // index of the device type
    uint8_t word = 2;                    // of the result in the slot
};

// A pipe query: device intervals while the draws count what it counts, summed when their results are in
struct Query {
    QT type;
    uint8_t kind = 0, dtype = 0; // kQueryOcc or kQueryPrims (0: a fence); index of the device type
    bool active = false, running = false;
    Qx* x = nullptr; // whose slots its intervals use
    uint64_t sum = 0, fence = 0;
    DevQuery open;
    gpu::Vec<DevQuery> ended;
};

struct Qx {
    gpu::Vec<Mob*> chunks;
    uint32_t slots = 0; // taken of the chunks
    gpu::Vec<DevQuery> idle[kTypes], orphans;
    gpu::Vec<Query*> active;
};

namespace {

constexpr uint32_t kDevType[kTypes] = {kQtOcclusion64, kQtPipelineStats, kQtSoStats};

Qx* qx(SvgaDev& d) {
    if (!d.gb.qx) d.gb.qx = usr::make<Qx>();
    return d.gb.qx;
}

volatile uint32_t* slot_mem(Qx& x, uint32_t slot) {
    return reinterpret_cast<volatile uint32_t*>(x.chunks[slot / kChunkSlots]->data.cpu + slot % kChunkSlots * kSlotBytes);
}

uint64_t open_seq(const SvgaDev& d) { return d.gb.ring[d.gb.open].bytes ? d.gb.seq_last + 1u : d.gb.seq_last; }

void drop(SvgaDev& d, const DevQuery& e) {
    (void)put3d(d, true, kCmdDestroyQuery, e.qid);
    co_give(d, kCoDxQuery, e.qid);
}

// A device query whose result is in is reused; its slot stays taken when it goes
void give(SvgaDev& d, Qx& x, const DevQuery& e) {
    if (!x.idle[e.type].push(e)) drop(d, e);
}

// Orphans of destroyed queries become idle once the device is past their end
void reclaim(SvgaDev& d, Qx& x) {
    for (uint32_t i = 0; i < x.orphans.size();) {
        if (!cb_passed(d, x.orphans[i].fence)) {
            ++i;
            continue;
        }
        give(d, x, x.orphans[i]);
        x.orphans[i] = x.orphans.back();
        x.orphans.pop();
    }
}

bool take(SvgaDev& d, Qx& x, uint32_t t, DevQuery& out) {
    reclaim(d, x);
    if (!x.idle[t].empty()) {
        out = x.idle[t].back();
        x.idle[t].pop();
        return true;
    }
    if (x.slots == x.chunks.size() * kChunkSlots) {
        Mob* m = usr::make<Mob>();
        if (!m || !x.chunks.reserve(x.chunks.size() + 1) || !mob_create(d, kPage, *m)) return usr::destroy(m), false;
        (void)x.chunks.push(m);
    }
    const uint32_t slot = x.slots, qid = co_take(d, kCoDxQuery);
    if (qid == kInvalidId) return false;
    const Mob& m = *x.chunks[slot / kChunkSlots];
    if (!put3d(d, true, kCmdDefineQuery, qid, kDevType[t], 0u) || !put3d(d, true, kCmdBindQuery, qid, m.id) ||
        !put3d(d, true, kCmdSetQueryOffset, qid, slot % kChunkSlots * kSlotBytes)) {
        co_give(d, kCoDxQuery, qid);
        return false;
    }
    ++x.slots, out.qid = qid, out.slot = slot, out.type = t;
    return true;
}

// The result of an ended interval: false while pending; lost: the device did not give it
bool result_of(SvgaDev& d, Qx& x, const DevQuery& e, bool wait, uint64_t& v, bool& lost) {
    // GL: results arrive in finite time, the buffer of the end goes to the device
    if (e.fence > d.gb.seq_last && !cb_flush(d)) return lost = true;
    if (!cb_passed(d, e.fence) && (!wait || !cb_wait(d, e.fence))) return lost = d.gb.lost;
    if (d.gb.lost) return lost = true;
    volatile uint32_t* s = slot_mem(x, e.slot);
    uint32_t st = abi::le32_to_cpu(s[0]);
    if (st != kQsSucceeded && st != kQsFailed) { // the device writes the slot at completion; asked again once
        if (!put3d(d, true, kCmdReadbackQuery, e.qid) || !cb_idle(d)) return lost = true;
        st = abi::le32_to_cpu(s[0]);
    }
    if (st != kQsSucceeded) return lost = true;
    const uint32_t w = e.word;
    v = abi::le32_to_cpu(s[w]) | uint64_t{abi::le32_to_cpu(s[w + 1])} << 32;
    return true;
}

// Sums the ended intervals whose results are in; true when none is left
bool collect(SvgaDev& d, Qx& x, Query& q, bool wait, bool& lost) {
    for (uint32_t i = 0; i < q.ended.size();) {
        uint64_t v = 0;
        if (!result_of(d, x, q.ended[i], wait, v, lost)) {
            ++i;
            continue;
        }
        q.sum += v;
        give(d, x, q.ended[i]);
        q.ended[i] = q.ended.back();
        q.ended.pop();
    }
    return q.ended.empty();
}

bool iv_begin(SvgaDev& d, Qx& x, Query& q, uint8_t word) {
    bool lost = false;
    (void)collect(d, x, q, false, lost);
    if (!q.ended.reserve(q.ended.size() + 1) || !take(d, x, q.dtype, q.open)) return false;
    q.open.word = word;
    slot_mem(x, q.open.slot)[0] = abi::cpu_to_le32(kQsNew); // as Mesa's vmw_query.c:73-75 before a begin
    if (!put3d(d, true, kCmdBeginQuery, q.open.qid)) return give(d, x, q.open), false;
    return q.running = true;
}

bool iv_end(SvgaDev& d, Query& q) {
    if (!put3d(d, true, kCmdEndQuery, q.open.qid)) return false;
    q.open.fence = d.gb.seq_last + 1u, q.running = false;
    (void)q.ended.push(q.open); // reserved at begin
    return true;
}

P::Query* create(FbDev* self, QT type, uint32_t stream) {
    SvgaDev& d = dev(self);
    const bool prims = type == QT::kPrimsGenerated || type == QT::kPrimsWritten;
    Qx* x = d.gb.ready ? qx(d) : nullptr;
    if (!x || stream || (type != QT::kSamplesPassed && type != QT::kFence && !prims)) return nullptr;
    Query* q = usr::make<Query>();
    if (!q) return nullptr;
    q->type = type, q->x = x, q->kind = type == QT::kFence ? 0 : prims ? kQueryPrims : kQueryOcc;
    q->dtype = type == QT::kPrimsGenerated ? 1 : type == QT::kPrimsWritten ? 2 : 0;
    return reinterpret_cast<P::Query*>(q);
}

void unlist(Qx& x, Query* q) {
    for (uint32_t i = 0; i < x.active.size(); ++i)
        if (x.active[i] == q) {
            x.active[i] = x.active.back();
            x.active.pop();
            return;
        }
}

bool end(FbDev* self, P::Query* hq) {
    SvgaDev& d = dev(self);
    Query* q = reinterpret_cast<Query*>(hq);
    Qx* x = d.gb.qx;
    if (!q->active || !x || x != q->x) return false;
    unlist(*x, q);
    q->active = false;
    if (q->type == QT::kFence) return q->fence = open_seq(d), true;
    return !q->running || iv_end(d, *q);
}

void destroy(FbDev* self, P::Query* hq) {
    SvgaDev& d = dev(self);
    Query* q = reinterpret_cast<Query*>(hq);
    if (!q) return;
    if (q->active) (void)end(self, hq);
    if (Qx* x = d.gb.qx; x && x == q->x)
        for (const DevQuery& e : q->ended) // the device may still write their slots
            if (!x->orphans.push(e)) drop(d, e);
    usr::destroy(q);
}

bool begin(FbDev* self, P::Query* hq) {
    SvgaDev& d = dev(self);
    Query* q = reinterpret_cast<Query*>(hq);
    Qx* x = d.gb.qx;
    if (q->active || !x || x != q->x || !x->active.push(q)) return false;
    return q->active = true;
}

QueryState result(FbDev* self, P::Query* hq, bool wait, uint64_t& value) {
    SvgaDev& d = dev(self);
    Query* q = reinterpret_cast<Query*>(hq);
    bool lost = d.gb.lost || q->x != d.gb.qx;
    if (lost) return QueryState::kLost;
    if (q->type == QT::kFence) {
        if (q->fence > d.gb.seq_last && !cb_flush(d)) return QueryState::kLost;
        if (!cb_passed(d, q->fence) && (!wait || !cb_wait(d, q->fence))) return d.gb.lost ? QueryState::kLost : QueryState::kPending;
        return d.gb.lost ? QueryState::kLost : QueryState::kReady;
    }
    if (!collect(d, *q->x, *q, wait, lost) && !lost) return QueryState::kPending;
    if (lost) return QueryState::kLost;
    value = q->sum;
    return QueryState::kReady;
}

} // namespace

bool query_sync(SvgaDev& d, uint32_t counts) {
    Qx* x = d.gb.qx;
    if (!x) return true;
    for (Query* q : x->active) {
        const bool want = (q->kind & counts) != 0;
        // generated: the input assembler's primitives or a GS's (GL 4.6 section 13.3), a new interval where that changes
        const uint8_t word = q->dtype != 1 ? 2u : counts & kQueryGs ? 10u : 4u;
        if (q->kind && q->running && want && q->open.word != word && !iv_end(d, *q)) return false;
        if (q->kind && want != q->running && !(want ? iv_begin(d, *x, *q, word) : iv_end(d, *q))) return false;
    }
    return true;
}

void query_hooks(FbDev& b) {
    b.pipe_query_create = create;
    b.pipe_query_destroy = destroy;
    b.pipe_query_begin = begin;
    b.pipe_query_end = end;
    b.pipe_query_result = result;
}

void query_fini(SvgaDev& d) {
    Qx* x = d.gb.qx;
    if (!x) return;
    d.gb.qx = nullptr;
    // queries that stay give kLost (Query::x); their device queries go with the context
    for (const auto& t : x->idle) for (const DevQuery& e : t) drop(d, e);
    for (const DevQuery& e : x->orphans) drop(d, e);
    for (Query* q : x->active) q->active = q->running = false;
    for (Mob* m : x->chunks) mob_destroy(d, *m), usr::destroy(m);
    usr::destroy(x);
}

} // namespace fb::svga
