// Standalone isolated VirtIO-Blk driver server
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/rawblk_main.h"

extern "C" [[gnu::section(".text.user_entry")]] void _start(uintptr_t /*task_id*/) {
    blk::run_rawblk_driver(blk::probe_virtio_blk_pci);
}
