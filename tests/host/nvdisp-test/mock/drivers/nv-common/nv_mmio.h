// Host-test replacement for nv_mmio.h: register access is routed into the display simulator
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "abi/ring.h"
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

namespace fb::nv {

inline constexpr uint64_t kMsec = 1'000'000ull;

uint32_t mock_rd(uint32_t reg);
void mock_wr(uint32_t reg, uint32_t v);
volatile uint32_t* mock_base();
// Byte accesses (the VGA windows): a test with a model sets these, others read and write mock_base()
inline uint8_t (*mock_rd8)(uint32_t reg) = nullptr;
inline void (*mock_wr8)(uint32_t reg, uint8_t v) = nullptr;

class Mmio {
public:
    constexpr Mmio() = default;
    explicit constexpr Mmio(volatile uint32_t*) {}

    [[nodiscard]] uint32_t rd(uint32_t reg) const { return mock_rd(reg); }
    void wr(uint32_t reg, uint32_t v) const { mock_wr(reg, v); }
    uint32_t mask(uint32_t reg, uint32_t clr, uint32_t set) const {
        const uint32_t old = rd(reg);
        wr(reg, (old & ~clr) | set);
        return old;
    }
    [[nodiscard]] uint64_t ns() const {
        uint32_t hi, lo;
        do {
            hi = rd(0x9410);
            lo = rd(0x9400);
        } while (hi != rd(0x9410));
        return (static_cast<uint64_t>(hi) << 32) | lo;
    }
    template <class Cond> [[nodiscard]] bool wait(uint64_t timeout_ns, Cond&& cond) const {
        const uint64_t end = ns() + timeout_ns;
        while (!cond()) {
            if (ns() > end) return cond();
        }
        return true;
    }
    [[nodiscard]] bool wait_eq(uint32_t reg, uint32_t m, uint32_t v, uint64_t timeout_ns = 2000 * kMsec) const {
        return wait(timeout_ns, [&] { return (rd(reg) & m) == v; });
    }
    [[nodiscard]] volatile uint32_t* base() const { return mock_base(); }
    [[nodiscard]] uint8_t rd8(uint32_t reg) const { return mock_rd8 ? mock_rd8(reg) : reinterpret_cast<volatile uint8_t*>(base())[reg]; }
    void wr8(uint32_t reg, uint8_t v) const {
        if (mock_wr8) mock_wr8(reg, v);
        else reinterpret_cast<volatile uint8_t*>(base())[reg] = v;
    }
};

class Pramin {
public:
    constexpr Pramin() = default;
    explicit constexpr Pramin(Mmio m) : m_(m) {}
    void wr32(uint64_t vram, uint32_t v) { m_.wr(slot(vram), v); }
    [[nodiscard]] uint32_t rd32(uint64_t vram) { return m_.rd(slot(vram)); }

private:
    uint32_t slot(uint64_t vram) {
        const uint64_t base = vram & ~0xfffffull;
        if (base != base_) {
            m_.wr(0x1700, static_cast<uint32_t>(base >> 16));
            base_ = base;
        }
        return 0x700000 + static_cast<uint32_t>(vram - base);
    }
    Mmio m_;
    uint64_t base_ = ~0ull;
};

// Driver log lines go to stderr; stdout carries the test results.
class Sys {
public:
    void init(abi::IoRing*) {}
    void log(const char* msg, size_t len) const { fwrite(msg, 1, len, stderr); }
    void yield() const {}
    static inline uint32_t working = 0; // still_working calls of blocking waits
    void still_working() const { ++working; }
    // Off unless a test enables it; then limited like the kernel's handle_dma_alloc
    static inline bool dma_ok = false;
    static inline uint64_t next_phys = 0x7f000000;
    bool dma_alloc(uintptr_t, uint32_t bytes, uint64_t& phys) const {
        if (!dma_ok || bytes > abi::kDmaAllocMaxPages * 4096u) return false;
        phys = next_phys, next_phys += bytes;
        return true;
    }
    // Kernel-placed allocations come from a region a test hands out (CPU memory with its physical address)
    static inline uint8_t* any_cpu = nullptr;
    static inline uint64_t any_phys = 0, any_left = 0;
    bool dma_alloc_any(uint32_t bytes, uint64_t& phys, uintptr_t& va) const {
        if (bytes > abi::kDmaAllocMaxPages * 4096u || bytes > any_left) return false;
        phys = any_phys, va = reinterpret_cast<uintptr_t>(any_cpu);
        any_cpu += bytes, any_phys += bytes, any_left -= bytes;
        return true;
    }
    static inline uint64_t freed = 0;
    bool dma_free(uintptr_t, uint32_t bytes) const { return (freed += bytes), true; }
};

} // namespace fb::nv
