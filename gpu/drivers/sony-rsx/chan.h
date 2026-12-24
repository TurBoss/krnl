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
constexpr uint32_t kAttrFifoSetup = 0x001, kAttrFifoContinue = 0x003, kAttrGraphResume = 0x201;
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

// GPU register pages (ps3rsx_error.c:114-137): device id order of the HAL's regions 5-7, interrupt enable register and
// LV1's boot value of it
constexpr uint32_t kPgraphIntr = 0x0100, kPgraphIntrError = 0x00100000, kPgraphFifo = 0x0720;
constexpr uint32_t kPfifoDmaMode = 0x0504, kPfifoCache1Push0 = 0x1200, kPfifoCache1Push1 = 0x1204, kPfifoCache1Put = 0x1210;
constexpr uint32_t kPfifoCache1Pull0 = 0x1250, kPfifoCache1Get = 0x1270, kPbusIntr = 0x0100;
constexpr uint32_t kTrapDrainMax = 4096, kFifoContinueMax = 256;
struct RegsDesc {
    uint32_t region, intr_en, boot;
};
constexpr RegsDesc kRegsDesc[kRegsCount] = {
    {kRegionPgraph, 0x013c, 0xffffffff}, {kRegionPfifo, 0x0140, 0x017d1111}, {kRegionPbus, 0x0140, 0xfffbffef}};

// Every LV1 error report clears the interrupt enables and only LV1's boot init sets them (ps3rsx_regs_init)
inline void regs_init(RsxDev& d) {
    for (uint32_t i = 0; i < kRegsCount; ++i) {
        d.regs[i] = map_region(d, static_cast<Region>(kRegsDesc[i].region), kRegsDesc[i].intr_en + 4);
        if (!d.regs[i]) {
            for (auto& r : d.regs) r = nullptr;
            return;
        }
        const uint32_t en = rd_be32(d.regs[i], kRegsDesc[i].intr_en);
        d.intr_en[i] = en ? en : kRegsDesc[i].boot; // zero after an error under an earlier instance
    }
}

// LV1 clears a faulting channel's DMA mode bit and does not set it again when the number is reused
inline void regs_chan_enable(RsxDev& d) {
    volatile uint8_t* fifo = d.regs[kRegsPfifo];
    if (fifo && d.hw_channel < 32) wr_be32(fifo, kPfifoDmaMode, rd_be32(fifo, kPfifoDmaMode) | 1u << d.hw_channel);
}

// A paused FIFO has CACHE1 PUSH0 or PULL0 bit 0 clear, which a continue sets; true if it was stopped (ps3rsx_fifo_unstall)
inline bool fifo_unstall(RsxDev& d) {
    volatile uint8_t* fifo = d.regs[kRegsPfifo];
    if (!fifo) return false;
    uint32_t n = 0;
    for (; n < kFifoContinueMax && !(rd_be32(fifo, kPfifoCache1Push0) & rd_be32(fifo, kPfifoCache1Pull0) & 1); ++n)
        (void)attribute(d, kAttrFifoContinue, 0, 0);
    return n != 0;
}

// Trapped methods dropped, PGRAPH's FIFO access back, a dead channel's methods out of CACHE1, the latched IOIF error
// acknowledged, the interrupt enables restored (ps3rsx_regs_recover)
inline void regs_recover(RsxDev& d) {
    volatile uint8_t* gr = d.regs[kRegsPgraph];
    volatile uint8_t* fifo = d.regs[kRegsPfifo];
    volatile uint8_t* bus = d.regs[kRegsPbus];
    for (uint32_t n = 0; n < kTrapDrainMax && (rd_be32(gr, kPgraphIntr) & kPgraphIntrError); ++n) {
        wr_be32(gr, kPgraphIntr, rd_be32(gr, kPgraphIntr));
        wr_be32(gr, kPgraphFifo, rd_be32(gr, kPgraphFifo) | 1);
        for (const uint64_t t = now_us(&d); d.ring && now_us(&d) - t < 10;) {}
    }
    wr_be32(gr, kPgraphFifo, rd_be32(gr, kPgraphFifo) | 1);
    const bool live = !d.dead && d.ring_cpu && (rd_be32(fifo, kPfifoCache1Push1) & 0xff) == d.hw_channel;
    if (!d.dead) regs_chan_enable(d);
    if (!live && rd_be32(fifo, kPfifoCache1Put) != rd_be32(fifo, kPfifoCache1Get)) {
        wr_be32(fifo, kPfifoCache1Pull0, 0);
        wr_be32(fifo, kPfifoCache1Get, rd_be32(fifo, kPfifoCache1Put));
        wr_be32(fifo, kPfifoCache1Pull0, 1);
    }
    wr_be32(bus, kPbusIntr, rd_be32(bus, kPbusIntr));
    const uint32_t pbus = rd_be32(bus, kPbusIntr);
    for (uint32_t i = 0; i < kRegsCount; ++i)
        wr_be32(d.regs[i], kRegsDesc[i].intr_en, d.intr_en[i] & (i == kRegsPbus ? ~pbus : ~0u));
}

// PGRAPH back on its FIFO (attribute 0x201); without the register pages one FIFO continue per error report LV1 may
// have paused it for: a continue on a running FIFO only enables it again (ps3rsx_gpu_resume)
inline void gpu_resume(RsxDev& d, uint32_t fifo_pauses) {
    if (d.regs[kRegsPgraph]) regs_recover(d);
    (void)attribute(d, kAttrGraphResume, 0, 0);
    if (d.regs[kRegsPfifo]) (void)fifo_unstall(d);
    else
        while (fifo_pauses--) (void)attribute(d, kAttrFifoContinue, 0, 0);
}

// GET = PUT = ring start, the skip words no-ops, then the SCE driver object on subchannel 0 (ps3rsx_chan_create)
inline bool chan_init(RsxDev& d) {
    uint32_t xdr_size = 0;
    volatile uint8_t* xdr = map_region(d, kRegionXdr, kRingBytes, &xdr_size);
    d.dma_control = map_region(d, kRegionDmaControl, 4096);
    d.reports = map_region(d, kRegionReports, kNotifyBase + kNotifyCount * kNotifyStride);
    if (!xdr || !d.dma_control || !d.reports || abi::kRsxIoBase + kRingBytes > kFifoAddrLimit) return false;
    d.xdr = const_cast<uint8_t*>(xdr), d.xdr_size = xdr_size;
    d.ring_cpu = reinterpret_cast<uint32_t*>(d.xdr);
    d.ring_gpu = abi::kRsxIoBase;
    d.ring_dw = kRingBytes / 4;
    for (uint32_t i = 0; i < d.ring_dw; ++i) d.ring_cpu[i] = 0;
    usr::io_mb();
    if (!attribute(d, kAttrFifoSetup, d.ring_gpu, d.ring_gpu)) return false;
    regs_chan_enable(d);
    (void)fifo_unstall(d);
    d.fence_seq = d.fence_done = rd_be32(d.dma_control, kFifoRef);
    d.last_get = 0, d.put = d.cur = nv04::kPushSkips, d.free = 0, d.dead = false;
    nv04::push1(&d, kSubcSw, nv04::kMthdObject, kHandleSwDriver);
    nv04::push_kick(&d);
    return !d.dead;
}

// Drops the queued work with GET = PUT = ring start (ps3rsx_chan_kill); its fences count as passed, then the SCE driver
// object again (ps3rsx_chan_revive)
inline bool chan_reset(RsxDev& d) {
    if (!d.ring_cpu || !attribute(d, kAttrFifoSetup, d.ring_gpu, d.ring_gpu)) return false;
    regs_chan_enable(d);
    (void)fifo_unstall(d);
    d.last_get = 0, d.put = d.cur = nv04::kPushSkips, d.free = 0, d.dead = false;
    d.fence_done = d.fence_seq;
    ++d.resets;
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

// Where a copy side lives for the RSX: its DMA object and the offset in it, and its bounds
struct XferSide {
    uint32_t dma;
    uint64_t start, end; // the side's first byte and end, in card offsets
    uint32_t base;       // card offset to DMA offset: added
};

// Local memory below vram_usable, or the system memory range (XDR after the ring) through the IO mapping
inline bool xfer_side(const RsxDev& d, uint64_t start, uint64_t end, XferSide& out) {
    if (end <= vram_usable(&d)) return out = {kHandleDmaVram, start, end, 0}, true;
    const uint64_t sys_lo = d.sys_base + kRingBytes, sys_hi = d.sys_base + d.xdr_size;
    if (!d.xdr || start < sys_lo || end > sys_hi) return false;
    out = {kHandleDmaXdr, start, end, static_cast<uint32_t>(d.ring_gpu - d.sys_base)};
    return true;
}

// Linear copies in local and system memory; the M2MF order within and between lines is undocumented: no overlap
inline bool m2mf_copy(RsxDev& d, const Area& dst, const Area& src, uint32_t w, uint32_t h, uint32_t bytes) {
    if (d.dead || !w || !h || !d.ring_cpu || dst.pitch > kM2mfMaxPitch || src.pitch > kM2mfMaxPitch) return false;
    const uint64_t line = uint64_t{w} * bytes;
    const uint64_t s0 = src.off + uint64_t{src.y} * src.pitch + uint64_t{src.x} * bytes;
    const uint64_t d0 = dst.off + uint64_t{dst.y} * dst.pitch + uint64_t{dst.x} * bytes;
    const uint64_t s_end = s0 + uint64_t{h - 1} * src.pitch + line, d_end = d0 + uint64_t{h - 1} * dst.pitch + line;
    XferSide in{}, out{};
    if (line > dst.pitch || line > src.pitch || !xfer_side(d, s0, s_end, in) || !xfer_side(d, d0, d_end, out)) return false;
    if (d0 < s_end && s0 < d_end) return false;
    nv04::push1(&d, kSubcXfer, nv04::kMthdObject, kHandleM2mf);
    const uint32_t dma[3] = {kNotifyHandle + (d.fence_seq + 1) % kNotifyCount, in.dma, out.dma};
    nv04::push(&d, kSubcXfer, kM2mfDmaNotify, dma, 3);
    for (uint32_t y = 0; y < h;) {
        const uint32_t n = h - y < kM2mfMaxLines ? h - y : kM2mfMaxLines;
        const uint32_t v[8] = {static_cast<uint32_t>(s0 + uint64_t{y} * src.pitch + in.base),
                               static_cast<uint32_t>(d0 + uint64_t{y} * dst.pitch + out.base),
                               src.pitch, dst.pitch, static_cast<uint32_t>(line), n, 1u << 8 | 1u, 0};
        nv04::push(&d, kSubcXfer, kM2mfOffsetIn, v, 8);
        y += n;
    }
    nv04::push_kick(&d);
    ++d.copies;
    return !d.dead;
}

// System memory for BOs in the XDR pool after the ring: zero copy, the RSX reads it coherently through the IO mapping
inline bool sys_init(RsxDev& d) {
    if (!d.xdr || d.xdr_size <= kRingBytes) return false;
    d.sys_base = (d.vram_size + 0xFFFFF) & ~uint64_t{0xFFFFF};
    if (!d.sys_heap.init(d.sys_base + kRingBytes, d.xdr_size - kRingBytes)) return false;
    d.base.sys_reach = d.xdr_size - kRingBytes;
    return true;
}

inline bool sys_take(RsxDev& d, uint64_t bytes, uint64_t& off, uint8_t*& cpu) {
    const uint64_t size = (bytes + 4095) & ~uint64_t{4095};
    if (!size || d.base.sys_used + size > d.base.sys_limit) return false;
    const uint64_t at = d.sys_heap.alloc(size, 4096);
    if (!at) return false;
    if (!d.sys_bos.push({at, size})) return d.sys_heap.release(at, size), false;
    cpu = d.xdr + (at - d.sys_base);
    for (uint64_t i = 0; i < size; ++i) cpu[i] = 0;
    d.base.sys_used += size;
    off = at;
    return true;
}

inline void sys_give(RsxDev& d, uint64_t off) {
    for (size_t i = 0; i < d.sys_bos.size(); ++i) {
        if (d.sys_bos[i].off != off) continue;
        d.sys_heap.release(off, d.sys_bos[i].size);
        d.base.sys_used -= d.sys_bos[i].size;
        d.sys_bos[i] = d.sys_bos[d.sys_bos.size() - 1];
        d.sys_bos.pop();
        return;
    }
}

inline uint8_t* sys_cpu(const RsxDev& d, uint64_t off, uint64_t bytes) {
    const uint64_t lo = d.sys_base + kRingBytes, hi = d.sys_base + d.xdr_size;
    return d.xdr && off >= lo && off <= hi && bytes <= hi - off ? d.xdr + (off - d.sys_base) : nullptr;
}

} // namespace fb::rsx
