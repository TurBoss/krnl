// Standalone isolated AHCI block driver server
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "abi/modinfo.h"
#include "drivers/rawblk_main.h"

KRNL_MOD_NAME("ahci-drv");
KRNL_MOD_ROLE("blk");
KRNL_MATCH_PCI("8086:2922");
KRNL_MATCH_PCI_CLASS("01:06");

extern "C" [[gnu::section(".text.user_entry")]] void _start(uintptr_t /*task_id*/) {
    blk::run_rawblk_driver(blk::probe_ahci_pci);
}
