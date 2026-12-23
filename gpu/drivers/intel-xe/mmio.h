// Intel Xe (DG1) register access, millisecond sleeps and console log (replaced by the host test mock)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "abi/endian.h"
#include "abi/pci.h"
#include "abi/ring.h"
#include "common/ring_client.h"
#include "common/stop.h"
#include "common/lru_cache.h"
#include <stddef.h>
#include <stdint.h>

namespace fb::xe {

class Mmio {
public:
    constexpr Mmio() = default;
    explicit Mmio(volatile uint8_t* base) : base_(base) {}

    [[nodiscard]] uint32_t rd(uint32_t reg) const {
        return abi::le32_to_cpu(*reinterpret_cast<volatile uint32_t*>(base_ + reg));
    }
    void wr(uint32_t reg, uint32_t v) const { *reinterpret_cast<volatile uint32_t*>(base_ + reg) = abi::cpu_to_le32(v); }
    // GGTT PTEs: one 64-bit store where the CPU has one, else low dword first.
    void wr64(uint32_t off, uint64_t v) const {
#if __SIZEOF_POINTER__ == 8
        *reinterpret_cast<volatile uint64_t*>(base_ + off) = abi::cpu_to_le64(v);
#else
        wr(off, static_cast<uint32_t>(v));
        wr(off + 4, static_cast<uint32_t>(v >> 32));
#endif
    }
    [[nodiscard]] uint64_t rd64(uint32_t off) const { return rd(off) | static_cast<uint64_t>(rd(off + 4)) << 32; }

private:
    volatile uint8_t* base_ = nullptr;
};

class Sys {
public:
    void init(abi::IoRing* ring) { ring_ = ring; }
    void sleep_ms(uint32_t ms) const {
        if (ring_) usr::sleep_ms(*ring_, ms ? ms : 1);
    }
    void yield() const {
        if (ring_) usr::ring_call(*ring_, usr::make_sqe(abi::OpCode::kYield, 0, 0, 0, 0, 0));
    }
    bool stopping() const { return usr::stop_requested(); } // waits for long work have to end
    void still_working() const {
        if (ring_) usr::still_working(*ring_);
    }
    uint64_t now_us() const { return ring_ ? usr::clock_us(*ring_) : 0; }
    // The device does no DMA now. With `keep` the kernel holds this process's DMA memory if it ends before a call without.
    int32_t dma_keep(uint32_t bdf, bool keep) const {
        abi::Sqe q = usr::make_sqe(abi::OpCode::kDevMap, 0, 0, 0, abi::kDevMapPciDmaKeep, 0);
        q.aux[0] = bdf, q.aux[1] = keep;
        return ring_ ? usr::ring_call(*ring_, q) : abi::kErrInval;
    }
    bool irq_claim(uint32_t irq) const {
        return ring_ && irq && usr::ring_call(*ring_, usr::make_sqe(abi::OpCode::kIrqClaim, irq, 0, 0, 0, 0)) == 0;
    }
    // Sleeps until the interrupt, one that came before counts, too: 1, 0 after the time, negative on errors
    int32_t irq_wait(uint32_t irq, uint32_t ms) const {
        int32_t r = abi::kErrInval;
        do r = ring_ ? usr::ring_call(*ring_, usr::make_sqe(abi::OpCode::kIrqWait, irq, 0, 0, ms, 0)) : r;
        while (r == abi::kErrAgain && !stopping());
        return r;
    }
    // Zeroed memory the device reaches as well; bus[i] is the address of its i-th 4 KiB page
    uint8_t* dma_alloc(uint32_t pages, uint64_t* bus, uint32_t* handle = nullptr) const {
        if (!ring_) return nullptr;
        const int32_t id = usr::ring_call(*ring_, usr::make_sqe(abi::OpCode::kShmCreate, 0, 0, pages * 4096u, 0, 0));
        if (id <= 0) return nullptr;
        uint64_t va = 0;
        abi::Sqe map = usr::make_sqe(abi::OpCode::kShmMap, static_cast<uint32_t>(id), 0, pages * 4096u, 0, 0);
        map.aux[0] = reinterpret_cast<uintptr_t>(&va);
        if (usr::ring_call(*ring_, map) < 0 || !va) return dma_free(static_cast<uint32_t>(id)), nullptr;
        for (uint32_t i = 0; i < pages; ++i) {
            abi::Sqe pin = usr::make_sqe(abi::OpCode::kDmaAlloc, static_cast<uint32_t>(id), 0, 4096u, 1u, 0);
            pin.offset = uint64_t{i} * 4096u, pin.aux[0] = reinterpret_cast<uintptr_t>(&bus[i]);
            if (usr::ring_call(*ring_, pin) < 0 || !bus[i]) return dma_free(static_cast<uint32_t>(id)), nullptr;
        }
        if (handle) *handle = static_cast<uint32_t>(id);
        return reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(va));
    }
    uint64_t ram_bytes() const { return ring_ ? usr::query_system_ram_bytes(*ring_) : 0; }
    void dma_free(uint32_t handle) const {
        if (ring_) usr::ring_call(*ring_, usr::make_sqe(abi::OpCode::kShmUnmap, handle, 0, 0, 0, 0));
    }
    void log(const char* msg, size_t len) const {
        if (!ring_) return;
        const int32_t fd = usr::p9_open(*ring_, "/dev/klog", abi::kOpenWrite);
        if (fd < 0) return;
        usr::ring_call(*ring_, usr::make_sqe(abi::OpCode::kWrite, static_cast<uint32_t>(fd),
                                             reinterpret_cast<uintptr_t>(msg), static_cast<uint32_t>(len), 0, 0));
        usr::ring_call(*ring_, usr::make_sqe(abi::OpCode::kClose, static_cast<uint32_t>(fd), 0, 0, 0, 0));
    }

private:
    abi::IoRing* ring_ = nullptr;
};

} // namespace fb::xe
