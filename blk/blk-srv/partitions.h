// Partition tables: Apple Partition Map, GPT and MBR with logical partitions
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/blk_drv.h"

namespace blk {

struct Partition {
    uint32_t number;       // from 1
    uint64_t start, count; // sectors
    char     label[24];
    char     uuid[37];     // of GPT, or disk signature and number of MBR; empty without one
    int32_t  ep;           // endpoint of the block service
};

// Appends the partitions of a disk, sorted by number, and returns the name of the scheme ("none" without one).
const char* read_partitions(BlkDev* dev, abi::IoRing& ring, usr::Vec<Partition>* out);

} // namespace blk
