// StarFive VisionFive 2 (JH7110): the device tree describes all that is in use so far
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "../common/platform.h"

// U-Boot may leave the device tree anywhere in RAM, so all of it is mapped.
constinit const riscv::Board riscv::kBoard{
    .name = "visionfive2",
    .firmware_size = 0,
    .defaults = {.ram_base = 0x40000000, .ram_end = 0, .timer_hz = 4'000'000,
                 .uart = {.base = 0x10000000, .irq = 32, .shift = 2, .width = 4},
                 .plic_base = 0x0c000000, .plic_irqs = 136, .plic_context = 2, .ecam_base = 0, .ecam_buses = 0},
    .node = nullptr,
    .devices = nullptr,
    .rtc_secs = nullptr,
};
