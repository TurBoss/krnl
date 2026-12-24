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

// Scans candidate PV sources for LVM2 labels and VG metadata, assembles user-facing logical volumes (linear, striped, raid0,
// raid1, mirror, raid5) and appends virtual BlkDev* instances to `out_lvs`. The volumes in `existing` get back the disks they
// were missing. Returns the number of LVs appended.
size_t discover_lvm2(abi::IoRing& ring, const PvSource* pvs, size_t pv_count, usr::Vec<BlkDev*>& out_lvs,
                     BlkDev* const* existing = nullptr, size_t existing_count = 0);

// Returns true if `dev` is a virtual LVM2 logical volume created by discover_lvm2().
bool is_lvm_dev(const BlkDev* dev);

// Whether `dev` is a logical volume with data on `pv`.
bool lvm_uses(const BlkDev* dev, const BlkDev* pv);

// The disk `pv` is gone. False if the volume cannot go on without it.
bool lvm_detach(BlkDev* dev, abi::IoRing& ring, const BlkDev* pv);

// Work in the background of a redundant volume: in how many microseconds there is some, all ones for never, and a piece of it.
uint64_t lvm_next_work(const BlkDev* dev, uint64_t now_us);
void lvm_work(BlkDev* dev, abi::IoRing& ring, uint64_t now_us);

// Marks the copies of a redundant volume as equal: before its disks lose their power.
bool lvm_quiesce(BlkDev* dev, abi::IoRing& ring);

// Compares all copies or the parity in the background and corrects them, and tries legs again that have failed.
bool lvm_resync(BlkDev* dev, abi::IoRing& ring);

// State of a redundant volume and its legs in one line; false for others.
bool lvm_describe(const BlkDev* dev, uint32_t (*number)(const BlkDev*), usr::Vec<char>& out);

} // namespace blk
