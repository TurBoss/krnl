// SGI IMPACT command FIFO, flow control, idle waits and fences
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/sgi-impact/impact.h"

namespace fb::impact {

namespace {
constexpr uint32_t kPollUs = 200000;
constexpr uint32_t kFifoBatch = 16;
uint64_t g_fence_emitted = 0, g_fence_retired = 0;

uint32_t dma_idle_mask(const ImpactDev* d) { return d->chip->xio ? 0x1effu : 0x1fu; }
} // namespace

// A board that stopped answering stays hung: later stores into its FIFO locked the XIO bus on the Octane
bool poll(ImpactDev* d, uint32_t off, uint32_t mask, uint32_t want, uint32_t us, const char* what) {
    if (d->hung) return false;
    const uint64_t end = now_us(d) + us;
    for (uint32_t n = 0;; ++n) {
        if ((rd(d, off) & mask) == want) return true;
        if (!(n & 0xff) && n && now_us(d) > end) break;
    }
    fault(d, what);
    return false;
}

bool wait_fifo(ImpactDev* d, uint32_t slots) {
    const Chip& c = *d->chip;
    if (d->hung) return false;
    slots = slots < c.cfifo_max ? slots : c.cfifo_max;
    const uint64_t end = now_us(d) + kPollUs;
    for (uint32_t n = 0; (rd(d, c.fifostatus) & c.cnt_mask) > c.cfifo_max - slots; ++n) {
        if (!(n & 0xff) && n && now_us(d) > end) {
            fault(d, "FIFO space");
            return false;
        }
    }
    return true;
}

bool wait_fifo_empty(ImpactDev* d) { return poll(d, d->chip->fifostatus, d->chip->cnt_mask, 0, kPollUs, "FIFO empty"); }

// IRIX's bounds: RE sync 2 s, RSS idle 3 s; nothing sets RE sync after a board reset
bool wait_dma_done(ImpactDev* d) {
    const Chip& c = *d->chip;
    return poll(d, c.dmabusy, dma_idle_mask(d), 0, kPollUs, "DMA busy") &&
           (d->was_reset || poll(d, c.status, 1, 1, 2000000, "RE sync")) && poll(d, c.status, 2, 2, 3000000, "RSS idle");
}

bool wait_dma_ready(ImpactDev* d) {
    fifo_w32(d, 0, kHqDmaReady);
    return poll(d, d->chip->dmabusy, 0x1eff, 0, kPollUs, "DMA ready") && poll(d, d->chip->status, 2, 2, kPollUs, "RSS idle");
}

// After a board->host transfer: HQ4 read DMA bits clear, then RSS idle; HQ3 the DMA done wait
bool wait_read_done(ImpactDev* d) {
    if (!d->chip->xio) return wait_dma_done(d);
    return poll(d, d->chip->dmabusy, kReadDmaBusy, 0, 3000000, "read DMA done") && poll(d, d->chip->status, 2, 2, 3000000, "RSS idle");
}

bool wait_idle(ImpactDev* d) { return wait_fifo_empty(d) && wait_dma_done(d); }

bool is_idle(ImpactDev* d) {
    const Chip& c = *d->chip;
    const uint32_t sync = d->was_reset ? 2u : 3u;
    return !(rd(d, c.fifostatus) & c.cnt_mask) && !(rd(d, c.dmabusy) & dma_idle_mask(d)) && (rd(d, c.status) & sync) == sync;
}

// DCB accesses (VC3, XMAP, DAC, DDC): ((giostatus & 0x1f) + 1) >> 1 below the call site's limit on HQ4; HQ3 counts
// whole entries against the limit - 2
bool dcb_wait(ImpactDev* d, uint32_t limit) {
    if (d->hung) return false;
    const Chip& c = *d->chip;
    const uint32_t gio = limit > 2 ? limit - 2 : limit;
    const uint64_t end = now_us(d) + kPollUs;
    for (uint32_t n = 0;; ++n) {
        const uint32_t v = rd(d, c.giostatus) & 0x1f;
        if (c.dcb_halved ? ((v + 1) >> 1) < limit : v < gio) return true;
        if (!(n & 0xff) && n && now_us(d) > end) break;
    }
    fault(d, "DCB FIFO");
    return false;
}

void fifo_w32(ImpactDev* d, uint32_t lo, uint32_t v) { wr(d, d->cfifo + lo, v); }
void fifo_pair(ImpactDev* d, uint64_t w) { w64(d->mmio, d->cfifo, w); }
void kport_cmd(ImpactDev* d, uint64_t w) { w64(d->mmio, d->chip->cfifop, w); }
void kport_w32(ImpactDev* d, uint32_t lo, uint32_t v) { wr(d, d->chip->cfifop + lo, v); }

bool fifo_write(ImpactDev* d, const uint64_t* w, uint32_t n) {
    for (uint32_t i = 0; i < n; ++i) {
        if (!(i % kFifoBatch) && !wait_fifo(d, 2 * kFifoBatch)) return false;
        fifo_pair(d, w[i]);
    }
    return true;
}

// gpu-srv calls this before every CPU access of host memory: the slots give back what the board drew
void hw_wait_idle_hook(FbDev* self) {
    ImpactDev* d = dev_of(self);
    if (!d->hung) wait_idle(d);
    slots_sync(d);
    g_fence_retired = g_fence_emitted;
}

void hw_flush_hook(FbDev*) {}

// The board has no sequence register: a fence has passed once the board was idle after it
uint64_t hw_fence_hook(FbDev*) { return ++g_fence_emitted; }

bool hw_fence_passed_hook(FbDev* self, uint64_t token) {
    if (token <= g_fence_retired) return true;
    ImpactDev* d = dev_of(self);
    if (d->hung || is_idle(d)) g_fence_retired = g_fence_emitted;
    return token <= g_fence_retired;
}

} // namespace fb::impact
