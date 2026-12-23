// Host test mock of the register access of intel-gen8: BAR0 with the GGTT in memory, system pages by bus address
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <map>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <vector>

#include "abi/endian.h"
#include "common/ring_client.h"

namespace fb::xe {

struct Card {
    static constexpr uint32_t kPage = 4096, kBar0 = 16u << 20, kPteBase = kBar0 / 2;
    struct Pages { uint8_t* cpu; std::vector<uint64_t> bus; };
    std::vector<uint32_t> regs = std::vector<uint32_t>(kBar0 / 4);
    std::map<uint32_t, Pages> pages;  // by handle
    std::map<uint64_t, uint8_t*> by_bus; // page bus address to CPU address
    uint64_t next_bus = 0xfff00000;   // passes 4 GiB
    uint32_t next_handle = 1;
    uint32_t errors = 0;
    void (*written)(uint32_t reg, uint32_t v) = nullptr; // after a write
    bool (*read)(uint32_t reg, uint32_t& v) = nullptr;   // answers a read instead of regs
    void (*tick)() = nullptr;                            // when the driver yields
    uint64_t now = 0, step = 0;                          // us, and what each look at the clock adds

    void wr(uint32_t reg, uint32_t v) {
        regs[reg / 4] = v;
        if (written) written(reg, v);
    }
    uint8_t* cpu(uint64_t bus) {
        const auto it = by_bus.find(bus & ~uint64_t{kPage - 1});
        return it == by_bus.end() ? nullptr : it->second + (bus & (kPage - 1));
    }
};
inline Card g_card;

class Mmio {
public:
    Mmio() = default;
    explicit Mmio(volatile uint8_t*) {}
    [[nodiscard]] uint32_t rd(uint32_t reg) const {
        uint32_t v = 0;
        return g_card.read && g_card.read(reg, v) ? v : g_card.regs[reg / 4];
    }
    void wr(uint32_t reg, uint32_t v) const { g_card.wr(reg, v); }
    void wr64(uint32_t off, uint64_t v) const { wr(off, static_cast<uint32_t>(v)), wr(off + 4, static_cast<uint32_t>(v >> 32)); }
    [[nodiscard]] uint64_t rd64(uint32_t off) const { return rd(off) | uint64_t{rd(off + 4)} << 32; }
};

class Sys {
public:
    void init(abi::IoRing*) {}
    void sleep_ms(uint32_t ms) const {
        g_card.now += g_card.step ? ms * 1000 : 0;
        if (g_card.tick) g_card.tick();
    }
    void yield() const {
        if (g_card.tick) g_card.tick();
    }
    uint64_t now_us() const { return g_card.now += g_card.step; }
    void still_working() const {}
    bool stopping() const { return false; }
    int32_t dma_keep(uint32_t, bool) const { return 0; }
    void log(const char* m, size_t n) const {
        if (getenv_log()) fwrite(m, 1, n, stdout);
    }
    uint8_t* dma_alloc(uint32_t n, uint64_t* bus, uint32_t* handle = nullptr) const {
        Card& c = g_card;
        void* p = mmap(nullptr, size_t{n} * Card::kPage, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        if (p == MAP_FAILED) return nullptr;
        Card::Pages m{static_cast<uint8_t*>(p), {}};
        for (uint32_t i = 0; i < n; ++i, c.next_bus += 3 * Card::kPage) { // never adjacent
            m.bus.push_back(bus[i] = c.next_bus);
            c.by_bus[c.next_bus] = m.cpu + size_t{i} * Card::kPage;
        }
        if (handle) *handle = c.next_handle;
        c.pages[c.next_handle++] = m;
        return m.cpu;
    }
    void dma_free(uint32_t handle) const {
        Card& c = g_card;
        const auto it = c.pages.find(handle);
        if (it == c.pages.end()) return void(++c.errors);
        for (uint64_t b : it->second.bus) c.by_bus.erase(b);
        munmap(it->second.cpu, it->second.bus.size() * Card::kPage);
        c.pages.erase(it);
    }

private:
    static bool getenv_log();
};

} // namespace fb::xe
