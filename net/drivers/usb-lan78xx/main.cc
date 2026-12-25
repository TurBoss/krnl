// Standalone Microchip LAN78xx USB Ethernet driver server
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "abi/modinfo.h"
#include "drivers/nic_server.h"
#include "drivers/usb-net.h"

KRNL_MOD_NAME("usb-lan78xx-drv");
KRNL_MOD_ROLE("net");
KRNL_MATCH_USB("0424:7800");
KRNL_MATCH_USB("0424:7850");

extern "C" [[gnu::section(".text.user_entry")]] void _start(uintptr_t /*task_id*/) {
    abi::IoRing ring;
    usr::ring_init(ring);
    net::run_usb_nic_server(ring, &net::kUsbLan78xx);
}
