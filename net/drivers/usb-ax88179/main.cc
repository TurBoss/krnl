// Standalone ASIX AX88179 USB Ethernet driver server
// SPDX-License-Identifier: GPL-2.0-only

#include "abi/modinfo.h"
#include "drivers/nic_server.h"
#include "drivers/usb-net.h"

KRNL_MOD_NAME("usb-ax88179-drv");
KRNL_MOD_ROLE("net");
KRNL_MATCH_USB("0b95:1790");
KRNL_MATCH_USB("0b95:178a");

extern "C" [[gnu::section(".text.user_entry")]] void _start(uintptr_t /*task_id*/) {
    abi::IoRing ring;
    usr::ring_init(ring);
    net::run_usb_nic_server(ring, &net::kUsbAx88179);
}
