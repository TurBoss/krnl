// LVM2 physical volume discovery, VG metadata parser, and virtual logical volume BlkDevs
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/blk_drv.h"

namespace blk {

// Candidate physical volume source: either a whole disk or a partition slice of one.
struct PvSource {
    BlkDev*  dev = nullptr;
    uint64_t start_lba = 0;    // starting LBA on dev (in dev's native sectors)
    uint64_t sector_count = 0; // total sectors in this candidate (in dev's native sectors)
    uint32_t sector_size = 512u;
};

// Scans candidate PV sources for LVM2 labels and VG metadata, assembles user-facing
// logical volumes (linear, striped, raid0, raid1), and appends virtual BlkDev* instances
// to `out_lvs`. Returns the number of logical volumes appended.
size_t discover_lvm2(abi::IoRing& ring, const PvSource* pvs, size_t pv_count, usr::Vec<BlkDev*>& out_lvs);

} // namespace blk
