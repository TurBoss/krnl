// Idle states that the firmware describes for the processors
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "power/cpu/processor.h"

namespace power {

// Hands the states of _CST or _LPI to the kernel.
struct IdleCount {
    uint32_t found = 0, used = 0; // the kernel refuses states that stop its timer, and those of CPUs it knows
};
IdleCount add_firmware_idle_states(abi::IoRing& ring, acpi::Client& acpi, const Processors& processors);

} // namespace power
