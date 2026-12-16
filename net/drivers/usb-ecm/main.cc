// Standalone isolated USB CDC ECM network driver server
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/nic_server.h"
#include "drivers/usb-net.h"

extern "C" [[gnu::section(".text.user_entry")]] void _start(uintptr_t /*task_id*/) {
    abi::IoRing ring;
    usr::ring_init(ring);
    net::run_nic_server(ring, [](abi::IoRing& r, const abi::PciDevInfo& p) {
        const net::UsbNetFraming* driver = &net::kUsbEcm;
        return net::probe_usb_net_pci(r, p, 0u, &driver, 1); // devmgr has bound the controller to this process
    });
}
