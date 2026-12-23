// Broadcom V3D job queue: binning and rendering, compute, hang recovery
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/bcm-v3d/job.h"
#include "drivers/bcm-v3d/cl_decode.h"
#include "common/ring_client.h"
#include "drivers/bcm-v3d/frame.h"
#include "common/klog.h"

namespace fb::v3d {

namespace {

void start(Device& d, Queue& q) {
    if (q.jobs.empty() || q.lost) {
        q.stage = Queue::kIdle;
        return;
    }
    const Job& j = q.jobs[0];
    dma_wmb();
    caches_invalidate(d);
    q.started_us = q.checked_us = d.now_us();
    q.seen_ca = q.seen_ra = 0;
    if (j.kind == Job::kCompute) {
        // CFG0 queues the dispatch, so it goes last (Linux v3d_csd_job_run)
        for (uint32_t i = 1; i < core::csd_cfgs(d.ver()); ++i) d.core_wr(core::csd_queued(d.ver(), i), j.csd[i]);
        d.core_wr(core::csd_queued(d.ver(), 0), j.csd[0]);
        q.stage = Queue::kComputing;
    } else if (j.bin_end) {
        d.core_wr(core::kPtbBpos, 0); // no overflow memory of an earlier frame (Linux v3d_bin_job_run)
        d.core_wr(core::kCt0Qma, j.tile_alloc);
        d.core_wr(core::kCt0Qms, j.tile_alloc_bytes);
        d.core_wr(core::kCt0Qts, core::kCtQtsEnable | j.tile_state);
        d.core_wr(core::ct_qba(0), j.bin_start);
        d.core_wr(core::ct_qea(0), j.bin_end);
        q.stage = Queue::kBinning;
    } else {
        d.core_wr(core::ct_qba(1), j.render_start);
        d.core_wr(core::ct_qea(1), j.render_end);
        q.stage = Queue::kRendering;
    }
}

void release_overflow(Device& d, Queue& q) {
    for (uint32_t i = 0; i < q.overflow.size(); ++i) bo_free(d, q.overflow[i]);
    q.overflow.clear();
}

void drop_all(Device& d, Queue& q) {
    for (uint32_t i = 0; i < q.jobs.size(); ++i)
        if (q.jobs[i].lost) *q.jobs[i].lost = true;
    q.done_seq = q.next_seq - 1;
    q.jobs.clear();
    release_overflow(d, q);
    q.stage = Queue::kIdle;
}

void finish(Device& d, Queue& q, bool lost = false) {
    if (lost && q.jobs[0].lost) *q.jobs[0].lost = true;
    q.done_seq = q.jobs[0].seq;
    for (uint32_t i = 1; i < q.jobs.size(); ++i) q.jobs[i - 1] = q.jobs[i];
    q.jobs.resize(q.jobs.size() - 1);
    release_overflow(d, q);
    start(d, q);
}

// The binner is out of tile list memory: it waits until it gets more
void feed_binner(Device& d, Queue& q) {
    Bo bo;
    if (!bo_alloc(d, kBinOverflowBytes, bo) || !q.overflow.push(bo)) {
        if (bo.valid()) bo_free(d, bo);
        usr::KlogLine(*d.ring).s("bcm-v3d: no memory for the binner");
        return; // the hang check recovers
    }
    d.core_wr(core::kPtbBpoa, bo.gpu);
    d.core_wr(core::kPtbBpos, bo.bytes);
}

// The packets at the current address of the stuck control list
void report_cl(Device& d, const Queue& q) {
    if (q.stage != Queue::kBinning && q.stage != Queue::kRendering) return;
    const uint32_t t = q.stage == Queue::kBinning ? 0 : 1;
    const uint32_t ca = d.core_rd(core::ct_ca(t)), ea = d.core_rd(core::ct_ea(t));
    usr::KlogLine(*d.ring).s("bcm-v3d: CL").u(t).s(" at ").x(ca, 8).s(" end ").x(ea, 8);
    uint32_t avail = 0;
    const uint8_t* at = q.cl_cpu ? q.cl_cpu(q.cl_ctx, ca, &avail) : nullptr;
    for (uint32_t n = 0; at && n < 4 && avail; ++n) {
        const uint32_t len = cl::length(d.ver(), at[0]);
        if (!len || len > avail) break;
        char line[160];
        cl::dump_packet(d.ver(), at, line, sizeof(line));
        usr::KlogLine(*d.ring).s("bcm-v3d:   ").s(line);
        at += len, avail -= len;
    }
}

// Reset and drop the running job; the jobs behind it start again
void recover(Device& d, Queue& q, const char* why) {
    ++q.hangs;
    usr::KlogLine(*d.ring).s("bcm-v3d: ").s(why).s(" in stage ").u(q.stage).s(", reset");
    report_cl(d, q);
    if (!reset(d)) {
        usr::KlogLine(*d.ring).s("bcm-v3d: reset failed, device lost");
        q.lost = true;
        return drop_all(d, q);
    }
    finish(d, q, true);
}

// Hung: no progress of the control list or the dispatch in kHangCheckUs (Linux v3d_gpu_reset_for_timeout)
bool hung(Device& d, Queue& q, uint64_t now) {
    if (now - q.checked_us < kHangCheckUs) return false;
    q.checked_us = now;
    uint32_t ca = 0, ra = 0;
    if (q.stage == Queue::kComputing) {
        ca = d.core_rd(core::csd_current(d.ver(), 4));
    } else {
        const uint32_t t = q.stage == Queue::kBinning ? 0 : 1;
        ca = d.core_rd(core::ct_ca(t)), ra = d.core_rd(core::ct_ra(t));
    }
    const bool same = ca == q.seen_ca && ra == q.seen_ra;
    q.seen_ca = ca, q.seen_ra = ra;
    return same;
}

} // namespace

uint64_t submit(Device& d, Queue& q, const Job& job) {
    if (q.lost || !d.ready) return 0;
    Job j = job;
    j.seq = q.next_seq;
    if (!q.jobs.push(j)) return 0;
    ++q.next_seq;
    if (q.stage == Queue::kIdle) start(d, q);
    return j.seq;
}

void progress(Device& d, Queue& q) {
    const Irqs irq = irq_service(d);
    if (irq.hub & hub::kIntMmu)
        usr::KlogLine(*d.ring).s("bcm-v3d: MMU fault at ").x(static_cast<uint32_t>(d.last_fault_va >> 32), 2)
            .x(static_cast<uint32_t>(d.last_fault_va)).s(" by ").x(d.last_fault_id, 4);
    if (irq.core & core::int_gmpv(d.ver()) || irq.hub & (d.ver() >= 71 ? hub::kIntGmpv71 : 0u))
        usr::KlogLine(*d.ring).s("bcm-v3d: GMP violation");
    if (q.stage == Queue::kIdle) return;
    if (irq.core & core::kIntOutOfMem && q.stage == Queue::kBinning) feed_binner(d, q);
    if (q.stage == Queue::kBinning && irq.core & core::kIntFlushDone) {
        const Job& j = q.jobs[0];
        d.core_wr(core::ct_qba(1), j.render_start);
        d.core_wr(core::ct_qea(1), j.render_end);
        q.stage = Queue::kRendering;
        q.checked_us = d.now_us(), q.seen_ca = q.seen_ra = 0;
    }
    const bool done = (q.stage == Queue::kRendering && irq.core & core::kIntFrameDone) ||
                      (q.stage == Queue::kComputing && irq.core & core::int_csd_done(d.ver()));
    if (done) {
        // TMU writes stay in the L2T until cleaned (Linux V3D_CSD_FLAG_CACHE_CLEAN, DRM_V3D_SUBMIT_CL_FLUSH_CACHE)
        if (q.jobs[0].clean_after && !caches_clean(d)) usr::KlogLine(*d.ring).s("bcm-v3d: cache clean timed out");
        return finish(d, q);
    }
    const uint64_t now = d.now_us();
    if (now - q.started_us > kJobLimitUs) return recover(d, q, "job time limit");
    if (hung(d, q, now)) recover(d, q, "no progress");
}

void stop_all(Device& d, Queue& q) {
    q.lost = !reset(d);
    drop_all(d, q);
}

bool wait(Device& d, Queue& q, uint64_t seq, uint64_t timeout_us) {
    const uint64_t t0 = d.now_us();
    uint64_t told = t0;
    for (;;) {
        progress(d, q);
        if (passed(q, seq)) return dma_rmb(), !q.lost;
        const uint64_t now = d.now_us();
        if (q.lost || now - t0 >= timeout_us) return false;
        if (now - told >= 1000000u) usr::still_working(*d.ring), told = now;
        uint64_t left = (timeout_us - (now - t0)) / 1000u + 1u;
        if (left > 100) left = 100; // hang checks run while the line is quiet
        if (d.irq_claimed)
            (void)usr::ring_call(*d.ring, usr::make_sqe(abi::OpCode::kIrqWait, d.irq, 0, 0, static_cast<uint32_t>(left), 0x3d5));
        else
            usr::sleep_ms(*d.ring, 1);
    }
}

} // namespace fb::v3d
