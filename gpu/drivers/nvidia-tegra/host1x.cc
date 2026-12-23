// NVIDIA Tegra20/30 host1x command DMA and sync points
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/nvidia-tegra/host1x.h"
#include "abi/endian.h"

namespace fb::tegra {

namespace {

// Sync block (Linux hw_host1x01_sync.h:44-160) and channel registers (hw_host1x01_channel.h:42-104)
constexpr uint32_t kSyncpt = 0x400, kSyncptCpuIncr = 0x700;
constexpr uint32_t kDmaStart = 0x14, kDmaPut = 0x18, kDmaGet = 0x1c, kDmaEnd = 0x20, kDmaCtrl = 0x24;
constexpr uint32_t kDmaStop = 1u << 0, kDmaGetRst = 1u << 1, kDmaInitGet = 1u << 2;

uintptr_t sync(const Host1x& h) { return h.base + kSyncOffset; }
uintptr_t chreg(const Channel& ch, uint32_t r) { return ch.host->base + ch.index * kChannelStride + r; }

uint32_t slots_free(const Channel& ch) {
    const uint32_t get = rd(chreg(ch, kDmaGet)) % ch.pb_bytes;
    return ((get + ch.pb_bytes - ch.put - 8u) % ch.pb_bytes) / 8u;
}

void push(Channel& ch, uint32_t a, uint32_t b) {
    ch.pb[ch.put / 4u] = abi::cpu_to_le32(a);
    ch.pb[ch.put / 4u + 1u] = abi::cpu_to_le32(b);
    ch.put = (ch.put + 8u) % ch.pb_bytes;
}

} // namespace

uint32_t syncpt_read(const Host1x& h, uint32_t id) { return rd(sync(h) + kSyncpt + id * 4u); }

void syncpt_cpu_incr(const Host1x& h, uint32_t id) { wr(sync(h) + kSyncptCpuIncr + id / 32u * 4u, 1u << (id % 32u)); }

bool syncpt_wait(const Host1x& h, uint32_t id, uint32_t thresh, uint32_t timeout_us) {
    for (uint32_t t = 0;; t += 10u) {
        if (syncpt_passed(syncpt_read(h, id), thresh)) return true;
        if (t >= timeout_us) return false;
        delay_us(10);
    }
}

bool channel_init(Channel& ch, const Host1x& h, uint32_t index, uint32_t* pb, uint32_t pb_iova, uint32_t pb_bytes,
                  uint32_t syncpt) {
    if (index >= h.channels || syncpt >= h.syncpts || !pb || pb_bytes < 16u || pb_bytes % 8u) return false;
    ch = Channel{&h, index, pb, pb_iova, pb_bytes, 0, syncpt, syncpt_read(h, syncpt)};
    pb[pb_bytes / 4u] = abi::cpu_to_le32(op::restart(0));
    // Linux cdma_hw.c:43-82: PUT, GET and END are offsets from DMASTART, END past the RESTART
    wr(chreg(ch, kDmaCtrl), kDmaStop);
    wr(chreg(ch, kDmaStart), pb_iova);
    wr(chreg(ch, kDmaPut), 0);
    wr(chreg(ch, kDmaEnd), pb_bytes + 4u);
    wr(chreg(ch, kDmaCtrl), kDmaStop | kDmaGetRst | kDmaInitGet);
    wr(chreg(ch, kDmaCtrl), 0);
    return true;
}

void channel_stop(Channel& ch) {
    if (!ch.host) return;
    (void)syncpt_wait(*ch.host, ch.syncpt, ch.fence, 1000000);
    wr(chreg(ch, kDmaCtrl), kDmaStop);
    ch.host = nullptr;
}

bool channel_submit(Channel& ch, uint32_t cls, uint32_t iova, uint32_t words, uint32_t incrs, uint32_t& fence) {
    if (!ch.host || !words) return false;
    const uint32_t need = 1u + (words + op::kGatherMax - 1u) / op::kGatherMax;
    if (need >= ch.pb_bytes / 8u) return false;
    for (uint32_t t = 0; slots_free(ch) < need; t += 10u) {
        if (t >= 1000000u) return false;
        delay_us(10);
    }
    push(ch, op::setclass(cls), op::kNop);
    for (uint32_t done = 0; done < words;) {
        const uint32_t n = words - done < op::kGatherMax ? words - done : op::kGatherMax;
        push(ch, op::gather(n), iova + done * 4u);
        done += n;
    }
    ch.fence += incrs;
    fence = ch.fence;
    wr(chreg(ch, kDmaPut), ch.put);
    return true;
}

} // namespace fb::tegra
