// Register access and system memory of the Intel i810/i815 driver
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "abi/ring.h"
#include "common/ring_client.h"
#include "drivers/common/gpu_util.h"

namespace fb::i810 {

inline void i810_mb() { __atomic_thread_fence(__ATOMIC_SEQ_CST); }

inline uint32_t r32(uintptr_t mmio, uintptr_t off) { return mmio_r32(mmio, off); }
inline void w32(uintptr_t mmio, uintptr_t off, uint32_t v) {
    mmio_w32(mmio, off, v);
    i810_mb();
}
inline uint16_t r16(uintptr_t mmio, uintptr_t off) { return *reinterpret_cast<volatile uint16_t*>(mmio + off); }
inline void w16(uintptr_t mmio, uintptr_t off, uint16_t v) {
    *reinterpret_cast<volatile uint16_t*>(mmio + off) = v;
    i810_mb();
}
inline uint8_t r8(uintptr_t mmio, uintptr_t off) { return *reinterpret_cast<volatile uint8_t*>(mmio + off); }
inline void w8(uintptr_t mmio, uintptr_t off, uint8_t v) {
    *reinterpret_cast<volatile uint8_t*>(mmio + off) = v;
    i810_mb();
}

// Contiguous zeroed memory below limit, mapped write-combining: the chip reads system memory without snooping
inline bool sys_contig(abi::IoRing* ring, uint32_t bytes, uint64_t limit, uint64_t& pa, uintptr_t& va) {
    uint64_t p = 0, v = 0;
    abi::Sqe q = usr::make_sqe(abi::OpCode::kDmaAlloc, 0, 0, bytes, abi::kDmaWc, 0);
    q.aux[0] = reinterpret_cast<uintptr_t>(&p), q.aux[1] = reinterpret_cast<uintptr_t>(&v), q.aux[2] = limit;
    if (!ring || usr::ring_call(*ring, q) != 0 || !p || !v || p + bytes > limit) return false;
    pa = p, va = static_cast<uintptr_t>(v);
    return true;
}

// Zeroed pages below 4 GiB, mapped write-combining; bus[i] is the address of page i
inline uint8_t* sys_pages(abi::IoRing* ring, uint32_t pages, uint64_t* bus, uint32_t& handle) {
    if (!ring || !pages) return nullptr;
    abi::Sqe q = usr::make_sqe(abi::OpCode::kShmCreate, 0, 0, pages * 4096u, abi::kShmDmaPages, 0);
    q.aux[2] = 1ull << 32;
    const int32_t id = usr::ring_call(*ring, q);
    if (id <= 0) return nullptr;
    uint64_t va = 0;
    q = usr::make_sqe(abi::OpCode::kShmMap, static_cast<uint32_t>(id), 0, 0, abi::kMapWc, 0);
    q.aux[0] = reinterpret_cast<uintptr_t>(&va);
    bool ok = usr::ring_call(*ring, q) == 0 && va;
    q = usr::make_sqe(abi::OpCode::kDmaAlloc, static_cast<uint32_t>(id), 0, pages * 4096u, abi::kDmaShmPages, 0);
    q.aux[0] = reinterpret_cast<uintptr_t>(bus);
    ok = ok && usr::ring_call(*ring, q) == 0;
    if (!ok) {
        usr::ring_call(*ring, usr::make_sqe(abi::OpCode::kShmUnmap, static_cast<uint32_t>(id), 0, 0, 0, 0));
        return nullptr;
    }
    handle = static_cast<uint32_t>(id);
    return reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(va));
}

inline void sys_free(abi::IoRing* ring, uint32_t handle) {
    if (ring && handle) usr::ring_call(*ring, usr::make_sqe(abi::OpCode::kShmUnmap, handle, 0, 0, 0, 0));
}

} // namespace fb::i810
