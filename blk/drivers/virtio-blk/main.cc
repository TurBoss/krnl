// Standalone isolated VirtIO-Blk driver server
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "abi/modinfo.h"
#include "drivers/rawblk_main.h"

KRNL_MOD_NAME("virtio-blk-drv");
KRNL_MOD_ROLE("blk");
KRNL_MATCH_PCI("1af4:1001");
KRNL_MATCH_PCI("1af4:1042");

extern "C" [[gnu::section(".text.user_entry")]] void _start(uintptr_t /*task_id*/) {
    blk::run_rawblk_driver(blk::probe_virtio_blk_pci);
}
