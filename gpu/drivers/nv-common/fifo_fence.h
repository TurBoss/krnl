// Shared NVIDIA PFIFO push-buffer ring reservation, fence ring-wrap emission, and fence wait helpers
// Shared by Fermi (nv-fermi/fifo.cc) and Tesla (nv-tesla/fifo.cc).
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/fb_drv.h"
#include <stdint.h>

namespace fb::nv {

// Reserves contiguous push-buffer ring space; drains the ring on wrap.
template <class Device, class FenceEmit, class FenceWait>
inline volatile uint32_t* push_ring_reserve(Device& d, uint32_t words, uint32_t fence_words,
                                            FenceEmit&& fence_emit, FenceWait&& fence_wait) {
    auto& c = d.chan;
    if (c.lost || words + 2 * fence_words > c.push_words) return nullptr;
    if (c.push_put + words + 2 * fence_words > c.push_words) {
        if (!fence_wait(d, fence_emit(d))) return nullptr;
        c.push_put = c.push_start = 0;
    }
    return d.cpu32(c.push.vram + c.push_put * 4ull);
}

// Commits pushed words up to `end` and marks pending work on the channel.
template <class Device>
inline void push_ring_commit(Device& d, volatile uint32_t* end) {
    auto& c = d.chan;
    c.push_put = static_cast<uint32_t>((reinterpret_cast<volatile uint8_t*>(end) - d.bar1 - c.push.vram) / 4);
    c.work = true;
    ++c.work_count;
}

// Emits a fence, draining and restarting the ring at 0 when landing in the reserved tail.
template <class Device, class WriteFence, class PollWrap, class OnLost>
inline uint32_t fence_ring_emit(Device& d, uint32_t fence_words, WriteFence&& write_fence,
                                PollWrap&& poll_wrap, OnLost&& on_lost) {
    auto& c = d.chan;
    if (c.lost) return c.seq;
    if (c.push_put + 2 * fence_words > c.push_words) {
        if (c.push_put + fence_words <= c.push_words) write_fence(d);
        if (!poll_wrap(d, c.seq)) {
            d.fail("fifo: fence timeout at ring wrap");
            on_lost(d);
            return c.seq;
        }
        c.push_put = c.push_start = 0;
    }
    if (c.push_put + fence_words > c.push_words) {
        d.fail("fifo: push buffer overflow");
        return c.seq;
    }
    write_fence(d);
    return c.seq;
}

// Waits for fence sequence `seq`, emitting/kicking if ahead, and runs diagnostics + loss handler on timeout.
template <class Device, class EmitAhead, class PushKick, class PollFn, class PollErrors, class OnTimeout, class OnLost>
inline bool fence_ring_wait(Device& d, uint32_t seq, EmitAhead&& emit_ahead, PushKick&& push_kick,
                            PollFn&& poll_fn, PollErrors&& poll_errors, OnTimeout&& on_timeout, OnLost&& on_lost) {
    if (d.chan.lost) return false;
    if (static_cast<int32_t>(seq - d.chan.seq) > 0) (void)emit_ahead(d);
    if (static_cast<int32_t>(seq - d.chan.seq_kicked) > 0) push_kick(d);
    if (poll_fn(d, seq)) return true;
    const char* before = d.status;
    poll_errors(d);
    if (d.status == before) d.fail("fifo: fence timeout");
    on_timeout(d, seq);
    on_lost(d);
    return false;
}

// One engine: requests are the fences; work after the newest one completes with the next.
template <class Chan>
inline bool hw_work_query(const Chan& c, uint32_t n, uint32_t done_seq, GpuWork& w) {
    if (n) return false;
    w = GpuWork{c.work_count, c.seq + 1, c.seq + (c.work ? 1u : 0u), done_seq};
    return true;
}

} // namespace fb::nv
