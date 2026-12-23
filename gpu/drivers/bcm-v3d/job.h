// Broadcom V3D job queue: binning and rendering, compute, hang recovery
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/vec.h"
#include "drivers/bcm-v3d/mem.h"

namespace fb::v3d {

// A binning list (optional) and the rendering list that draws what it binned, or a compute dispatch
struct Job {
    enum Kind : uint8_t { kFrame, kCompute } kind = kFrame;
    uint32_t bin_start = 0, bin_end = 0; // bin_end 0: nothing to bin
    uint32_t tile_alloc = 0, tile_alloc_bytes = 0, tile_state = 0;
    uint32_t render_start = 0, render_end = 0;
    uint32_t csd[8] = {}; // queued configuration words, CFG0 last as it starts the dispatch
    bool clean_after = false; // shaders wrote memory through the TMU: clean the L2T when done
    bool* lost = nullptr;     // set when a reset dropped the job, if given
    uint64_t seq = 0;
};

// In-order queue; seq numbers pass in submission order. The GPU runs one job at a time.
struct Queue {
    gpu::Vec<Job> jobs;      // waiting, the first one runs
    gpu::Vec<Bo> overflow;   // binner memory handed out on OOM, kept until its frame is done
    uint64_t next_seq = 1, done_seq = 0; // 64 bits: they never wrap
    enum Stage : uint8_t { kIdle, kBinning, kRendering, kComputing } stage = kIdle;
    uint64_t started_us = 0, checked_us = 0;
    uint32_t seen_ca = 0, seen_ra = 0;
    uint32_t hangs = 0;
    bool lost = false; // the last reset failed
    // CPU view of control list memory for hang reports, optional
    const uint8_t* (*cl_cpu)(void* ctx, uint32_t gpu, uint32_t* avail) = nullptr;
    void* cl_ctx = nullptr;
};

constexpr uint32_t kHangCheckUs = 500000;     // no progress in this time: hung (Linux v3d_sched.c)
constexpr uint32_t kJobLimitUs = 10000000;    // progress without end is stopped, too

// 0 when the queue cannot take it
uint64_t submit(Device& d, Queue& q, const Job& job);
// Advances the queue on finished work, OOM and hangs; never blocks
void progress(Device& d, Queue& q);
// Waits until seq passed, at most timeout_us; false on timeout or a lost device
bool wait(Device& d, Queue& q, uint64_t seq, uint64_t timeout_us);
// Reset; all queued jobs count as done
void stop_all(Device& d, Queue& q);
inline bool passed(const Queue& q, uint64_t seq) { return q.done_seq >= seq; }
// The last job queued, 0 for none
inline uint64_t last_seq(const Queue& q) { return q.next_seq - 1; }

} // namespace fb::v3d
