// PS3 RSX channel on the HAL's LV1 context: push ring in the XDR pool, FIFO setup, fences and M2MF copies
// Channel and transfer parts of René's ps3rsx DRM driver (ps3rsx_chan.c, ps3rsx_xfer.c) on nv-common/nv04_chan.h
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "common/hwio.h"
#include "drivers/nv-common/nv04_chan.h"
#include "drivers/sony-rsx/rsx_dev.h"

namespace fb::rsx {

// dma_control words and LV1 objects of every context [ps3rsx_drv.h:121-140, docs/fifo-and-objects.md]
constexpr uint32_t kFifoPut = 0x40, kFifoGet = 0x44, kFifoRef = 0x48;
constexpr uint32_t kHandleDmaVram = 0xfeed0000, kHandleDmaXdr = 0xfeed0001, kHandleSwDriver = 0xcafebabe;
constexpr uint32_t kHandleM2mf = 0x3137c0de;
constexpr uint32_t kAttrFifoSetup = 0x001;
constexpr uint32_t kRingBytes = 64u << 10;
constexpr uint32_t kFifoAddrLimit = 0x20000000; // jump and call offsets have 29 bits

constexpr uint32_t kSubcSw = 0, kSubcXfer = 6; // Mesa nv30 never binds 6 (ps3rsx_xfer.c)
constexpr uint32_t kMthdReference = 0x0050;
constexpr uint32_t kM2mfNop = 0x0100, kM2mfNotify = 0x0104, kM2mfDmaNotify = 0x0180, kM2mfOffsetIn = 0x030c;
constexpr uint32_t kNotifyBase = 0x1000, kNotifyStride = 0x40, kNotifyHandle = 0x66604200, kNotifyCount = 8;
constexpr uint32_t kM2mfMaxLines = 2047, kM2mfMaxPitch = 0x7fff;
constexpr uint32_t kFenceWaitMs = 2000;

// nv04_chan.h hooks
inline uint32_t ring_get(RsxDev* d) {
    const uint32_t get = rd_be32(d->dma_control, kFifoGet) - d->ring_gpu;
    if (get < d->ring_dw * 4) d->last_get = get / 4; // inside a CALLed buffer the last ring position bounds it
    return d->last_get;
}
inline void ring_put(RsxDev* d, uint32_t words) {
    usr::io_mb(); // the ring is coherent XDR: ordering only
    wr_be32(d->dma_control, kFifoPut, d->ring_gpu + words * 4);
    d->put = words, ++d->kicks;
}
inline void ring_word(RsxDev* d, uint32_t v) {
    d->ring_cpu[d->cur++] = abi::cpu_to_be32(v);
    ++d->words;
}
inline uint32_t ring_words(const RsxDev* d) { return d->ring_dw - 1; }
inline uint32_t ring_base(const RsxDev* d) { return d->ring_gpu; }
inline uint64_t now_us(RsxDev* d) { return d->ring ? usr::clock_us(*d->ring) : 0; }
inline void sleep_ms(RsxDev* d, uint32_t ms) {
    if (d->ring) usr::sleep_ms(*d->ring, ms);
}
inline void lockup(RsxDev* d, const char* where) {
    ++d->lockups;
    d->dead = d->base.hw_lost = true;
    if (d->ring)
        usr::KlogLine(*d->ring).s("sony-rsx: channel lockup ").s(where).s(": GET ").x(rd_be32(d->dma_control, kFifoGet))
            .s(" PUT ").x(d->ring_gpu + d->put * 4).s(" REF ").x(rd_be32(d->dma_control, kFifoRef));
}
inline uint64_t vram_usable(const RsxDev* d) { return d->base.vram_bytes; }

// GET = PUT = ring start, the skip words no-ops, then the SCE driver object on subchannel 0 (ps3rsx_chan_create)
inline bool chan_init(RsxDev& d) {
    uint32_t xdr_size = 0;
    volatile uint8_t* xdr = map_region(d, kRegionXdr, kRingBytes, &xdr_size);
    d.dma_control = map_region(d, kRegionDmaControl, 4096);
    d.reports = map_region(d, kRegionReports, kNotifyBase + kNotifyCount * kNotifyStride);
    if (!xdr || !d.dma_control || !d.reports || abi::kRsxIoBase + kRingBytes > kFifoAddrLimit) return false;
    d.ring_cpu = reinterpret_cast<uint32_t*>(const_cast<uint8_t*>(xdr));
    d.ring_gpu = abi::kRsxIoBase;
    d.ring_dw = kRingBytes / 4;
    for (uint32_t i = 0; i < d.ring_dw; ++i) d.ring_cpu[i] = 0;
    usr::io_mb();
    if (!attribute(d, kAttrFifoSetup, d.ring_gpu, d.ring_gpu)) return false;
    d.fence_seq = d.fence_done = rd_be32(d.dma_control, kFifoRef);
    d.last_get = 0, d.put = d.cur = nv04::kPushSkips, d.free = 0, d.dead = false;
    nv04::push1(&d, kSubcSw, nv04::kMthdObject, kHandleSwDriver);
    nv04::push_kick(&d);
    return !d.dead;
}

inline volatile uint8_t* notifier(RsxDev& d, uint32_t slot) { return d.reports + kNotifyBase + slot * kNotifyStride; }

// Done: the front end passed the reference and the M2MF engine wrote the fence's notifier (status word 3 = 0)
inline bool fence_passed(RsxDev& d, uint32_t seq) {
    if (d.dead || static_cast<int32_t>(d.fence_done - seq) >= 0) return true;
    if (static_cast<int32_t>(rd_be32(d.dma_control, kFifoRef) - seq) < 0) return false;
    const uint32_t slot = seq % kNotifyCount;
    if (d.notify_seq[slot] == seq && rd_be32(notifier(d, slot), 12)) return false;
    d.fence_done = seq;
    return true;
}

inline bool fence_wait(RsxDev& d, uint32_t seq) {
    return nv04::wait_for(&d, [seq](RsxDev* x) { return fence_passed(*x, seq); }, "fence");
}

// The M2MF engine on its subchannel with notifier slot, both buffers in local memory
inline void m2mf_bind(RsxDev& d, uint32_t slot) {
    nv04::push1(&d, kSubcXfer, nv04::kMthdObject, kHandleM2mf);
    const uint32_t dma[3] = {kNotifyHandle + slot, kHandleDmaVram, kHandleDmaVram};
    nv04::push(&d, kSubcXfer, kM2mfDmaNotify, dma, 3);
}

// A notifier written after the NOP behind the copies, then the reference (ps3rsx_xfer_submit, ps3rsx_chan_fence_emit)
inline uint32_t fence_emit(RsxDev& d) {
    if (d.dead) return d.fence_seq;
    const uint32_t seq = d.fence_seq + 1, slot = seq % kNotifyCount;
    if (d.notify_seq[slot] && !fence_wait(d, d.notify_seq[slot])) return d.fence_seq;
    volatile uint8_t* n = notifier(d, slot);
    for (uint32_t i = 0; i < 4; ++i) wr_be32(n, i * 4, ~0u);
    usr::io_mb();
    m2mf_bind(d, slot);
    nv04::push1(&d, kSubcXfer, kM2mfNotify, 0);
    nv04::push1(&d, kSubcXfer, kM2mfNop, 0);
    nv04::push1(&d, kSubcSw, kMthdReference, seq);
    nv04::push_kick(&d);
    if (d.dead) return d.fence_seq;
    d.notify_seq[slot] = seq, d.fence_seq = seq;
    return seq;
}

// Linear copies in local memory; the M2MF order within and between lines is undocumented: no overlap
inline bool m2mf_copy(RsxDev& d, const Area& dst, const Area& src, uint32_t w, uint32_t h, uint32_t bytes) {
    if (d.dead || !w || !h || !d.ring_cpu || dst.pitch > kM2mfMaxPitch || src.pitch > kM2mfMaxPitch) return false;
    const uint64_t line = uint64_t{w} * bytes;
    const uint64_t s0 = src.off + uint64_t{src.y} * src.pitch + uint64_t{src.x} * bytes;
    const uint64_t d0 = dst.off + uint64_t{dst.y} * dst.pitch + uint64_t{dst.x} * bytes;
    const uint64_t s_end = s0 + uint64_t{h - 1} * src.pitch + line, d_end = d0 + uint64_t{h - 1} * dst.pitch + line;
    if (line > dst.pitch || line > src.pitch || s_end > vram_usable(&d) || d_end > vram_usable(&d)) return false;
    if (d0 < s_end && s0 < d_end) return false;
    m2mf_bind(d, (d.fence_seq + 1) % kNotifyCount);
    for (uint32_t y = 0; y < h;) {
        const uint32_t n = h - y < kM2mfMaxLines ? h - y : kM2mfMaxLines;
        const uint32_t v[8] = {static_cast<uint32_t>(s0 + uint64_t{y} * src.pitch), static_cast<uint32_t>(d0 + uint64_t{y} * dst.pitch),
                               src.pitch, dst.pitch, static_cast<uint32_t>(line), n, 1u << 8 | 1u, 0};
        nv04::push(&d, kSubcXfer, kM2mfOffsetIn, v, 8);
        y += n;
    }
    nv04::push_kick(&d);
    ++d.copies;
    return !d.dead;
}

} // namespace fb::rsx
