// Standalone isolated USB RNDIS network driver server
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "abi/modinfo.h"
#include "drivers/nic_server.h"
#include "drivers/usb-net.h"

KRNL_MOD_NAME("usb-rndis-drv");
KRNL_MOD_ROLE("net");
KRNL_MATCH_USB_CLASS("02:02:ff");
KRNL_MATCH_USB_CLASS("e0:01:03");

extern "C" [[gnu::section(".text.user_entry")]] void _start(uintptr_t /*task_id*/) {
    abi::IoRing ring;
    usr::ring_init(ring);
    net::run_usb_nic_server(ring, &net::kUsbRndis);
}
