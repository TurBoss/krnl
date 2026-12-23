// Register access, DMA memory, interrupt waits and time of the PowerVR PCX2 driver; the host test has its own
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "common/ring_client.h"
#include "drivers/common/gpu_util.h"

namespace fb::pcx {

inline uint32_t rd(uintptr_t regs, uint32_t idx) { return mmio_r32(regs, idx * 4u); }
inline void wr(uintptr_t regs, uint32_t idx, uint32_t v) { mmio_w32(regs, idx * 4u, v); }

// Contiguous DMA memory below limit (0: any), isa: below 16 MiB; false when there is none
inline bool dma_alloc(abi::IoRing* io, uint32_t bytes, bool isa, uint64_t limit, uint64_t& bus, uint8_t*& va) {
    uint64_t pa = 0, v = 0;
    abi::Sqe q = usr::make_sqe(abi::OpCode::kDmaAlloc, 0, 0, bytes, isa ? abi::kDmaIsa : 0u, 0);
    q.aux[0] = reinterpret_cast<uintptr_t>(&pa), q.aux[1] = reinterpret_cast<uintptr_t>(&v), q.aux[2] = limit;
    if (!io || usr::ring_call(*io, q) != 0 || !pa || !v) return false;
    bus = pa, va = reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(v));
    return true;
}
inline void dma_free(abi::IoRing* io, uint8_t* va, uint32_t bytes) {
    if (io && va) (void)usr::ring_call(*io, usr::make_sqe(abi::OpCode::kUnmap, 0, reinterpret_cast<uintptr_t>(va), bytes, 0, 0));
}
inline void irq_wait(abi::IoRing* io, uint32_t irq, uint32_t ms) {
    if (io) (void)usr::ring_call(*io, usr::make_sqe(abi::OpCode::kIrqWait, irq, 0, 0, ms, 0));
}
inline uint64_t now_us(abi::IoRing* io) { return io ? usr::clock_us(*io) : 0; }
inline void sleep_ms(abi::IoRing* io, uint32_t ms) {
    if (io) usr::sleep_ms(*io, ms);
}

} // namespace fb::pcx
