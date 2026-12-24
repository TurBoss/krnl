// VMware SVGA II port access and waiting (replaced by the host test model)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "common/ring_client.h"
#include "core/vec.h"

namespace fb::svga {

#if defined(__i386__) || defined(__x86_64__)
inline uint32_t port_in32(uint16_t port) {
    uint32_t v = 0;
    asm volatile("inl %1, %0" : "=a"(v) : "Nd"(port));
    return v;
}
inline void port_out32(uint16_t port, uint32_t v) { asm volatile("outl %0, %1" : : "a"(v), "Nd"(port)); }
#else
inline uint32_t port_in32(uint16_t) { return 0xffffffffu; }
inline void port_out32(uint16_t, uint32_t) {}
#endif

// Zeroed memory the device reaches by physical address, one bus address per 4 KiB page
struct DevMem {
    uint32_t shm = 0, bytes = 0;
    uint8_t* cpu = nullptr;
    gpu::Vec<uint64_t> bus;
};

struct Sys {
    abi::IoRing* ring = nullptr;
    void yield() const { usr::ring_call(*ring, usr::make_sqe(abi::OpCode::kYield, 0, 0, 0, 0, 0)); }
    void sleep_ms(uint32_t ms) const { usr::sleep_ms(*ring, ms); }
    uint64_t now_us() const { return usr::clock_us(*ring); }

    // contiguous: one physical range (at most abi::kDmaAllocMaxPages), else pages anywhere
    bool mem_alloc(uint32_t bytes, bool contiguous, DevMem& m) const {
        bytes = (bytes + 4095u) & ~4095u;
        uint64_t pa = 0;
        auto q = usr::make_sqe(abi::OpCode::kShmCreate, 0, 0, bytes, contiguous ? abi::kShmDma : abi::kShmDmaPages, 0);
        if (contiguous) q.aux[0] = reinterpret_cast<uintptr_t>(&pa);
        const int32_t id = usr::ring_call(*ring, q);
        if (id <= 0) return false;
        m.shm = static_cast<uint32_t>(id), m.bytes = bytes;
        m.cpu = reinterpret_cast<uint8_t*>(usr::shm_map(*ring, m.shm));
        bool ok = m.cpu && m.bus.resize(bytes / 4096u);
        if (ok && contiguous)
            for (uint32_t i = 0; i < m.bus.size(); ++i) m.bus[i] = pa + uint64_t{i} * 4096u;
        else if (ok) {
            q = usr::make_sqe(abi::OpCode::kDmaAlloc, m.shm, 0, bytes, abi::kDmaShmPages, 0);
            q.aux[0] = reinterpret_cast<uintptr_t>(m.bus.data());
            ok = usr::ring_call(*ring, q) == 0;
        }
        if (ok) __builtin_memset(m.cpu, 0, bytes);
        else mem_free(m);
        return ok;
    }
    void mem_free(DevMem& m) const {
        if (m.shm) (void)usr::shm_unmap(*ring, m.shm);
        m.shm = 0, m.bytes = 0, m.cpu = nullptr;
        m.bus.clear();
    }
};

} // namespace fb::svga
