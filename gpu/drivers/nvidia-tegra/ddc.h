// NVIDIA Tegra20/30 I2C controller in packet mode, polled, as DDC adapter of the generic I2C core
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/nvidia-tegra/soc.h"
#include "core/vec.h"
#include "core/i2c.h"

namespace fb::tegra {

struct I2cBus {
    i2c::Adapter ad;
    const Soc* soc = nullptr;
    uintptr_t base = 0;
    uint32_t clk = 0, src_reg = 0; // CAR clock/reset id and CLK_SOURCE register
    uint32_t bus_hz = 100000;
};

// Controller by physical address: phys of a Tegra20 or Tegra30 general purpose I2C block (not the Tegra20 DVC)
bool i2c_bus_init(I2cBus& b, const Soc& s, uintptr_t va, uint32_t phys, uint32_t bus_hz);
// Resets and configures the controller (Linux tegra_i2c_init for Tegra20/30)
bool i2c_bus_reset(I2cBus& b);
// All EDID blocks of the sink (E-DDC segments), false without a readable base block
bool ddc_read_edid(I2cBus& b, gpu::Vec<uint8_t>& out);

} // namespace fb::tegra
