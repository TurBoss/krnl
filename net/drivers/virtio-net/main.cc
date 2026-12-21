// Standalone isolated VirtIO-Net network driver server
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "abi/modinfo.h"
#include "drivers/nic_server.h"

KRNL_MOD_NAME("virtio-net-drv");
KRNL_MOD_ROLE("net");
KRNL_MATCH_PCI("1af4:1000");
KRNL_MATCH_PCI("1af4:1041");

extern "C" [[gnu::section(".text.user_entry")]] void _start(uintptr_t /*task_id*/) {
    abi::IoRing ring;
    usr::ring_init(ring);
    net::run_nic_server(ring, net::probe_virtio_net_pci);
}
