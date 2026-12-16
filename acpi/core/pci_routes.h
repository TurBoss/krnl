// Interrupt routing of the PCI buses: _PRT and the interrupt links
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "abi/pci.h"
#include "acpi/core/device.h"

namespace acpi {

// Adds the routes of all buses in segment 0. Links without an interrupt, or with one they do not offer, get one.
// Problems go to log, one per line. False when out of memory.
bool pci_routes(Aml& a, const Machine& m, usr::Vec<abi::PciIrqRoute>& routes, Text& log);

} // namespace acpi
