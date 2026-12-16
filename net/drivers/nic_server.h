// Isolated network driver server shared by the standalone NIC drivers
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/nic.h"

namespace net {

// Probes the PCI function named by the "pci=BB:SS.F" argument and serves it; does not return.
[[noreturn]] void run_nic_server(abi::IoRing& ring, NicDev* (*probe)(abi::IoRing&, const abi::PciDevInfo&));
// Serves a NIC that has been probed.
[[noreturn]] void serve_nic(abi::IoRing& ring, NicDev* nic);

} // namespace net
