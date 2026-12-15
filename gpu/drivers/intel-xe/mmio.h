// Intel Xe (DG1) register access, millisecond sleeps and console log (replaced by the host test mock)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "abi/endian.h"
#include "abi/ring.h"
#include "common/ring_client.h"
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
        if (ring_) usr::ring_call(*ring_, usr::make_sqe(abi::OpCode::kSleep, 0, 0, 0, ms ? ms : 1, 0));
    }
    void yield() const {
        if (ring_) usr::ring_call(*ring_, usr::make_sqe(abi::OpCode::kYield, 0, 0, 0, 0, 0));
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
