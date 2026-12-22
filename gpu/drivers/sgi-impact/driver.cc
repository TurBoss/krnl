// SGI IMPACT (MGRAS) on XIO: probe, host memory and the kernel services of the driver
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/sgi-impact/impact.h"

#include "common/klog.h"
#include "usr/usr.h"

namespace fb::impact {

namespace {
constexpr size_t kHostBytes = size_t{64} << 20;

bool host_memory(ImpactDev* d) {
    uint64_t va = 0;
    abi::Sqe mp = usr::make_sqe(abi::OpCode::kMap, 0, 0, static_cast<uint32_t>(kHostBytes), abi::kProtRead | abi::kProtWrite | abi::kMapLazy, 0);
    mp.aux[0] = reinterpret_cast<uintptr_t>(&va);
    if (usr::ring_call(*d->ring, mp) != 0 || !va) return false;
    d->base.pixels = reinterpret_cast<volatile uint32_t*>(static_cast<uintptr_t>(va));
    d->base.vram_bytes = kHostBytes;
    return dma_alloc(d, abi::kDmaAllocMaxPages * 4096u, d->pool); // the staging pool (the largest kDmaAlloc)
}

} // namespace

uint64_t now_us(ImpactDev* d) { return usr::clock_us(*d->ring); }
void sleep_ms(ImpactDev* d, uint32_t ms) { usr::sleep_ms(*d->ring, ms); }

bool dma_alloc(ImpactDev* d, uint32_t bytes, DmaBuf& out) {
    bytes = (bytes + 4095u) & ~4095u;
    if (bytes > abi::kDmaAllocMaxPages * 4096u) return false;
    uint64_t pa = 0, va = 0;
    abi::Sqe sqe = usr::make_sqe(abi::OpCode::kDmaAlloc, 0, 0, bytes, 0, 0);
    sqe.aux[0] = reinterpret_cast<uintptr_t>(&pa);
    sqe.aux[1] = reinterpret_cast<uintptr_t>(&va);
    if (usr::ring_call(*d->ring, sqe) != 0 || !pa || !va || pa >> 44) return false; // table entries: 32-bit page numbers
    out.va = reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(va)), out.pa = pa, out.bytes = bytes;
    return true;
}

void fault(ImpactDev* d, const char* what) {
    if (d->hung) return;
    d->hung = true;
    usr::KlogLine(*d->ring).s("[sgi-impact] ").s(what).s(" timed out, board hung");
}

} // namespace fb::impact

namespace fb {

// The board the PROM brought up: its 1280x1024 timing stays until a mode is set
FbDev* probe_sgi_impact(abi::IoRing& ring, const abi::PlatformDevInfo& dev) {
    using namespace impact;
    if (dev.kind != abi::kPlatformSgiImpact || !dev.mmio_va || dev.mmio_size < kMmioSize) return nullptr;
    ImpactDev& d = g_impact;
    d = ImpactDev{};
    d.ring = &ring, d.chip = &kHq4, d.mmio = static_cast<uintptr_t>(dev.mmio_va);
    d.cfifo = d.chip->cfifo, d.cfifo_hw = d.chip->fifo_val[0];
    d.dma_flag_ok = d.chip->flags != 0;
    if (!host_memory(&d)) return nullptr;
    if (!board_start(&d)) return nullptr;
    usr::KlogLine(ring).s("[sgi-impact] ").s(d.board_name).s(", ").u(d.num_ge).s(" GE, ").u(d.num_rss).s(" RSS, TRAM ").u(d.tram_mb).s(" MiB, monitor ID ").x(d.monitor_id);
    return &d.base;
}

} // namespace fb
