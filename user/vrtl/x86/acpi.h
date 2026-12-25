// vrtl: what the machine tells the guest about itself by ACPI
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "vm.h"

namespace vrtl {

constexpr uint16_t kAcpiEvent = 0x600, kAcpiControl = 0x604, kAcpiTimer = 0x608, kAcpiResetPort = 0xCF9; // the first ones as QEMU's PC
constexpr uint32_t kAcpiTables = 0xF0000;                                                               // the RSDP, in the area of a BIOS

void write_acpi(Vm& vm, uint32_t cpus, uint16_t level_irqs);

} // namespace vrtl
