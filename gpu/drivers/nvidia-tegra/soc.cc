// NVIDIA Tegra20/30 clocks, resets and power partitions of the GPU driver
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/nvidia-tegra/soc.h"

namespace fb::tegra {

IoHooks g_io;

namespace {

// CAR set/clear registers per bank of 32 clocks: L, H, U, V, W (Linux drivers/clk/tegra/clk.h:21-52)
constexpr uint32_t kEnbSet[5] = {0x320, 0x328, 0x330, 0x440, 0x448};
constexpr uint32_t kRstSet[5] = {0x300, 0x308, 0x310, 0x430, 0x438};

// PMC (Linux drivers/soc/tegra/pmc.c:88-93)
constexpr uint32_t kPwrgateToggle = 0x30, kToggleStart = 1u << 8;
constexpr uint32_t kRemoveClamping = 0x34, kPwrgateStatus = 0x38;

// MC client hot reset of Tegra30 (Linux drivers/memory/tegra/tegra30.c:1199-1216)
constexpr uint32_t kMcHotresetCtrl = 0x200, kMcHotresetStatus = 0x204;

bool car_bank(uint32_t clk, uint32_t& bank, uint32_t& bit) {
    bank = clk / 32u;
    bit = 1u << (clk % 32u);
    return bank < 5u;
}

bool poll(uintptr_t reg, uint32_t mask, uint32_t want, uint32_t us) {
    for (uint32_t t = 0; t <= us; t += 10u) {
        if ((rd(reg) & mask) == want) return true;
        delay_us(10);
    }
    return false;
}

void mc_hotreset(const Soc& s, uint32_t client, bool on) {
    if (!s.mc || !s.t30() || client >= 32u) return;
    const uint32_t bit = 1u << client;
    const uint32_t v = rd(s.mc + kMcHotresetCtrl);
    wr(s.mc + kMcHotresetCtrl, on ? v | bit : v & ~bit);
    if (on) (void)poll(s.mc + kMcHotresetStatus, bit, bit, 1000);
}

} // namespace

void clk_enable(const Soc& s, uint32_t clk, bool on) {
    uint32_t bank = 0, bit = 0;
    if (!s.car || !car_bank(clk, bank, bit)) return;
    wr(s.car + kEnbSet[bank] + (on ? 0u : 4u), bit);
}

void rst_assert(const Soc& s, uint32_t clk, bool on) {
    uint32_t bank = 0, bit = 0;
    if (!s.car || !car_bank(clk, bank, bit)) return;
    wr(s.car + kRstSet[bank] + (on ? 0u : 4u), bit);
}

void clk_source(const Soc& s, uint32_t reg, uint32_t parent, uint32_t div_x2) {
    if (!s.car) return;
    wr(s.car + reg, (parent & 3u) << 30 | (div_x2 & 0xFFu));
}

bool partition_on(const Soc& s, uint32_t part) {
    return s.pmc && (rd(s.pmc + kPwrgateStatus) >> part & 1u);
}

bool partition_power_up(const Soc& s, uint32_t part, const uint32_t* clks, size_t n, uint32_t mc_flush) {
    if (!s.pmc || !s.car) return false;
    mc_hotreset(s, mc_flush, true);
    for (size_t i = 0; i < n; ++i) rst_assert(s, clks[i], true);
    delay_us(20);
    if (!partition_on(s, part)) {
        bool on = false;
        // The PMC drops a toggle that collides with a hardware-initiated one: retry (Linux pmc.c:633-645)
        for (int retry = 0; retry < 100 && !on; ++retry) {
            if (!poll(s.pmc + kPwrgateToggle, kToggleStart, 0, 100)) continue;
            wr(s.pmc + kPwrgateToggle, kToggleStart | part);
            on = poll(s.pmc + kPwrgateStatus, 1u << part, 1u << part, 100);
        }
        if (!on) return false;
    }
    delay_us(20);
    for (size_t i = 0; i < n; ++i) clk_enable(s, clks[i], true);
    delay_us(20);
    wr(s.pmc + kRemoveClamping, 1u << part);
    delay_us(20);
    for (size_t i = 0; i < n; ++i) rst_assert(s, clks[i], false);
    mc_hotreset(s, mc_flush, false);
    delay_us(20);
    return true;
}

} // namespace fb::tegra
