// Host test mock of the register access: a GTT in memory, system pages that know who still maps them, and a place for engines
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <map>
#include <stddef.h>
#include <stdint.h>
#include <sys/mman.h>
#include <vector>

namespace fb::xe {

struct Card {
    static constexpr uint32_t kPage = 4096, kPteBase = 2u << 20, kFlush = 0x101008;
    struct Pages { uint8_t* cpu; std::vector<uint64_t> bus; };
    std::vector<uint32_t> regs = std::vector<uint32_t>((4u << 20) / 4);
    std::map<uint32_t, Pages> pages; // by handle
    uint64_t next_bus = 0xff000000;  // passes 4 GiB
    uint32_t next_handle = 1;
    uint64_t most = ~0ull;           // pages until the system has no more
    uint64_t held = 0;
    bool     stale = false;          // entries changed since the last flush
    uint32_t errors = 0;
    void   (*written)(uint32_t reg, uint32_t v) = nullptr; // after a write
    uint64_t now = 0, step = 0;      // us, and what each look at the clock adds

    void wr(uint32_t reg, uint32_t v) {
        if (reg >= kPteBase) stale = true;
        else if (reg == kFlush) stale = false;
        regs[reg / 4] = v;
        if (written) written(reg, v);
    }
};
inline Card g_card;

class Mmio {
public:
    [[nodiscard]] uint32_t rd(uint32_t reg) const { return g_card.regs[reg / 4]; }
    void wr(uint32_t reg, uint32_t v) const { g_card.wr(reg, v); }
};

class Sys {
public:
    void sleep_ms(uint32_t ms) const { g_card.now += g_card.step ? ms * 1000 : 0; }
    void yield() const {}
    uint64_t now_us() const { return g_card.now += g_card.step; }
    void still_working() const {}
    bool stopping() const { return false; }
    void log(const char*, size_t) const {}
    uint8_t* dma_alloc(uint32_t n, uint64_t* bus, uint32_t* handle = nullptr) const {
        Card& c = g_card;
        if (n > c.most - c.held) return nullptr;
        void* p = mmap(nullptr, size_t{n} * Card::kPage, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        if (p == MAP_FAILED) return nullptr;
        Card::Pages m{static_cast<uint8_t*>(p), {}};
        for (uint32_t i = 0; i < n; ++i, c.next_bus += 3 * Card::kPage) m.bus.push_back(bus[i] = c.next_bus); // never adjacent
        c.held += n;
        if (handle) *handle = c.next_handle;
        c.pages[c.next_handle++] = m;
        return m.cpu;
    }
    // The GPU must have lost them by now: no entry points there, and the old ones were flushed.
    void dma_free(uint32_t handle) const;
};

} // namespace fb::xe
