// Run with c++ -std=c++20 -Iinclude -I. scripts/test-agp-gart.cc kern/agp.cc -o tmp/test-agp-gart
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "kern/agp.h"
#include <cassert>
#include <cstdio>
#include <vector>

using namespace kern::agp;

namespace {
uint32_t config[64]; // the host bridge 00:00.0
uint32_t read32(uint8_t bus, uint8_t slot, uint8_t fn, uint16_t reg) {
    assert(!bus && !slot && !fn && reg < 256 && !(reg & 3));
    return config[reg / 4];
}
void write32(uint8_t bus, uint8_t slot, uint8_t fn, uint16_t reg, uint32_t val) {
    assert(!bus && !slot && !fn && reg < 256 && !(reg & 3));
    if (reg == 0x90) val = (val & ~0x00ff0000u) | (config[reg / 4] & ~val & 0x00ff0000u); // ERRSTS bits 15:8 clear on 1
    config[reg / 4] = val;
}
} // namespace

int main() {
    hal::HalOps hal{};
    hal.pci_read32 = read32;
    hal.pci_write32 = write32;

    assert(!chipset(0x8086, 0x7192)); // 440BX without AGP
    assert(!chipset(0x8086, 0x1237));
    const Chipset* bx = chipset(0x8086, 0x7190);
    assert(bx && chipset(0x8086, 0x7180) && chipset(0x8086, 0x71a0) && bx->ops->reach == 1ull << 32);

    // Enable as intel_configure, flush as intel_tlbflush, disable as intel_cleanup with GTLB and ATTBASE off
    const Bridge b{0, 0, 0};
    config[0x50 / 4] = 0xffff0000u | 1u << 10 | 3u, config[0x90 / 4] = 0x00050000u | 0x11u, config[0xb4 / 4] = 0x38u;
    bx->ops->enable(hal, b, 0x1234000);
    assert(config[0xb8 / 4] == 0x1234000 && config[0xb0 / 4] == 0x2280 && config[0x50 / 4] == (0xffff0000u | 1u << 9 | 3u));
    assert(config[0x90 / 4] == 0x11u && config[0xb4 / 4] == 0x38u);
    bx->ops->flush(hal, b);
    assert(config[0xb0 / 4] == 0x2280);
    bx->ops->disable(hal, b);
    assert(config[0xb8 / 4] == 0 && config[0xb0 / 4] == 0x2200 && config[0x50 / 4] == (0xffff0000u | 3u) && config[0xb4 / 4] == 0x38u);
    assert(bx->ops->pte(0x7654000) == 0x7654017u);

    // Command: highest common rate, side band and fast writes of both, the smaller request queue
    assert(command(0x1f000207u, 0x07000203u, 0) == (0x07000000u | kEnable | kSideBand | 2u));
    assert(command(0x1f000207u, 0x07000213u, 0) == (0x07000000u | kEnable | kSideBand | 2u)); // fast writes of one only
    assert(command(0x1f000217u, 0x07000213u, 0) == (0x07000000u | kEnable | kSideBand | kFastWrite | 2u));
    assert(command(0x1f000204u, 0x07000203u, 0) == (0x07000000u | kEnable | kSideBand | 2u)); // a bridge with only 4x
    assert(command(0x1f000207u, 0x07000207u, 1u) == (0x07000000u | kEnable | 1u));           // 1x, no side band allowed
    assert(command(0x1f000204u, 0x07000200u, 0) == 0);

    // Table: free entries at the scratch page, bindings tagged per page, unbind of a part, runs dropped per tag
    constexpr uint32_t kCount = 64;
    std::vector<uint32_t> entries(kCount), tags(kCount);
    Table t;
    t.init(bx->ops, entries.data(), tags.data(), kCount, 0x9000);
    for (uint32_t i = 0; i < kCount; ++i) assert(t.entry(i) == 0x9017u && !t.tag(i));
    assert(t.in_range(0, kCount) && !t.in_range(1, kCount) && !t.in_range(kCount, 1) && !t.in_range(3, 0) && !t.in_range(1, ~0u));
    t.bind(4, 8, 7, [](uint32_t i) { return hal::PhysAddr{0x100000} + i * 4096u; });
    t.bind(12, 2, 9, [](uint32_t i) { return hal::PhysAddr{0x200000} + i * 4096u; });
    assert(!t.unbound(10, 4) && t.unbound(0, 4) && t.unbound(14, 50));
    assert(t.entry(4) == 0x100017u && t.entry(11) == 0x107017u && t.entry(13) == 0x201017u && t.tag(13) == 9);
    std::vector<std::pair<uint32_t, uint32_t>> drops;
    auto drop = [&](uint32_t tag, uint32_t n) { drops.push_back({tag, n}); };
    t.clear(10, 4);
    assert(t.entry(10) == 0x9017u && t.entry(13) == 0x9017u && t.tag(10) == 7 && t.entry(9) == 0x105017u);
    t.untag(10, 4, drop);
    assert(drops.size() == 2 && drops[0] == std::make_pair(7u, 2u) && drops[1] == std::make_pair(9u, 2u) && t.unbound(10, 4));
    drops.clear();
    t.clear(0, kCount), t.untag(0, kCount, drop);
    assert(drops.size() == 1 && drops[0] == std::make_pair(7u, 6u));
    for (uint32_t i = 0; i < kCount; ++i) assert(t.entry(i) == 0x9017u && !t.tag(i));
    std::puts("agp gart ok");
    return 0;
}
