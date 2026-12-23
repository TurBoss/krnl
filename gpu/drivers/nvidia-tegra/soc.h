// NVIDIA Tegra20/30 SoC services of the GPU driver: register access, clocks, resets, power partitions
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

namespace fb::tegra {

// All register accesses of the driver go through these hooks, so the host tests run it against models
struct IoHooks {
    uint32_t (*rd)(uintptr_t addr);
    void (*wr)(uintptr_t addr, uint32_t val);
    void (*delay_us)(uint32_t us);
};
extern IoHooks g_io;
inline uint32_t rd(uintptr_t a) { return g_io.rd(a); }
inline void wr(uintptr_t a, uint32_t v) { g_io.wr(a, v); }
inline void delay_us(uint32_t us) { g_io.delay_us(us); }

enum class Chip : uint8_t { kTegra20, kTegra30 };

// Mapped blocks shared by the parts of the driver (VA of each block, 0 if absent)
struct Soc {
    Chip chip = Chip::kTegra30;
    uintptr_t car = 0, pmc = 0, mc = 0;
    bool t30() const { return chip == Chip::kTegra30; }
};

// CAR peripheral clock and reset bits, the same on Tegra20 and Tegra30 (Linux include/dt-bindings/clock/tegra30-car.h)
enum Clk : uint32_t {
    kClkGr2d = 21, kClkGr3d = 24, kClkDisp2 = 26, kClkDisp1 = 27, kClkHost1x = 28, kClkHdmi = 51,
    kClkGr3d2 = 98, // Tegra30 only
};

void clk_enable(const Soc& s, uint32_t clk, bool on);
void rst_assert(const Soc& s, uint32_t clk, bool on);
// CLK_SOURCE_* register: parent in bits 31:30, 7.1 divider (divisor = div_x2 / 2 + 1) in bits 7:0
void clk_source(const Soc& s, uint32_t reg, uint32_t parent, uint32_t div_x2);

// PMC power partitions (Linux include/soc/tegra/pmc.h)
enum Partition : uint32_t { kPart3d = 1, kPart3d1 = 13 };
bool partition_on(const Soc& s, uint32_t part);
// Linux power-up order: resets on, partition on, clocks on, clamps off, resets off; mc_flush: MC client of the
// partition held in hot reset meanwhile (Tegra30), or ~0u
bool partition_power_up(const Soc& s, uint32_t part, const uint32_t* clks, size_t n, uint32_t mc_flush);

} // namespace fb::tegra
