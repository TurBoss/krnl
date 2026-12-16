// Fixed hardware described by the FADT
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "acpi/core/aml.h"

namespace acpi {

// A block of registers in memory or I/O space.
struct Block {
    uint8_t space = 0;
    uint64_t addr = 0;
    uint32_t len = 0; // bytes
};

struct Fadt {
    Block pm1_event[2], pm1_control[2], pm_timer, gpe[2];
    uint64_t dsdt = 0, facs = 0;
    uint32_t smi_command = 0, flags = 0;
    uint32_t gpe1_base = 0; // number of the first event of gpe[1]
    uint16_t sci = 0;
    uint8_t enable = 0;     // value for smi_command that hands the hardware to the OS
    uint8_t pstates = 0;    // and the one for the performance states, 0 when it needs none

    bool hw_reduced() const { return flags & 1u << 20; }
    bool fixed_power_button() const { return !(flags & 1u << 4) && !hw_reduced(); }
    bool fixed_sleep_button() const { return !(flags & 1u << 5) && !hw_reduced(); }
};

bool parse_fadt(const uint8_t* t, size_t len, Fadt& out);

} // namespace acpi
