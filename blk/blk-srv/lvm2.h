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
// logical volumes (linear, striped, raid0, raid1, raid5), and appends virtual BlkDev*
// instances to `out_lvs`. Any LV whose full name ("lvm:<vg>-<lv>") matches an entry in
// `existing_names[0..existing_count)` is skipped. Returns the number of LVs appended.
size_t discover_lvm2(abi::IoRing& ring, const PvSource* pvs, size_t pv_count,
                     usr::Vec<BlkDev*>& out_lvs,
                     const char* const* existing_names = nullptr, size_t existing_count = 0);

// Returns true if `dev` is a virtual LVM2 logical volume created by discover_lvm2().
bool is_lvm_dev(const BlkDev* dev);

// Whether `dev` is a logical volume with data on `pv`.
bool lvm_uses(const BlkDev* dev, const BlkDev* pv);

// Resynchronizes redundant LVM2 logical volumes:
// - RAID1: copies each sector from the first readable leg to all other healthy legs.
// - RAID5: recomputes parity across every stripe row (or reconstructs a single failed
//          data leg from the remaining N-1 legs).
// Returns true on success (or for non-redundant linear/striped/raid0 volumes).
bool resync_lvm_lv(BlkDev* dev, abi::IoRing& ring);

} // namespace blk
