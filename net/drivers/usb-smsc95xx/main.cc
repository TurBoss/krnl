// Standalone SMSC LAN95xx USB Ethernet driver server
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "abi/modinfo.h"
#include "drivers/nic_server.h"
#include "drivers/usb-net.h"

KRNL_MOD_NAME("usb-smsc95xx-drv");
KRNL_MOD_ROLE("net");
KRNL_MATCH_USB("0424:9500");
KRNL_MATCH_USB("0424:9505");
KRNL_MATCH_USB("0424:9530");
KRNL_MATCH_USB("0424:9730");
KRNL_MATCH_USB("0424:9900");
KRNL_MATCH_USB("0424:9901");
KRNL_MATCH_USB("0424:9902");
KRNL_MATCH_USB("0424:9903");
KRNL_MATCH_USB("0424:9904");
KRNL_MATCH_USB("0424:9905");
KRNL_MATCH_USB("0424:9906");
KRNL_MATCH_USB("0424:9907");
KRNL_MATCH_USB("0424:9908");
KRNL_MATCH_USB("0424:9909");
KRNL_MATCH_USB("0424:9e00");
KRNL_MATCH_USB("0424:9e01");
KRNL_MATCH_USB("0424:9e08");
KRNL_MATCH_USB("0424:ec00");
KRNL_MATCH_USB("0878:1400");
KRNL_MATCH_USB("184f:0051");

extern "C" [[gnu::section(".text.user_entry")]] void _start(uintptr_t /*task_id*/) {
    abi::IoRing ring;
    usr::ring_init(ring);
    net::run_usb_nic_server(ring, &net::kUsbSmsc95xx);
}
