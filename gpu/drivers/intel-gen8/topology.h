// Intel Gen8 to Gen11 slices, subslices and EUs from the fuse mirror registers
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

namespace fb::gen8 {

// FUSE2 (0x9120) and MIRROR_EU_DISABLE0..2 (0x9134..0x913c); on ICL 0x9134 EU disable, 0x9138 slice and 0x913c
// subslice fuses. raw[0] is FUSE2, raw[1..3] those at 0x9134, 0x9138, 0x913c.
inline constexpr uint32_t kFuse2 = 0x9120, kFuseMirror = 0x9134;

struct Topology {
    uint32_t raw[4]{};
    uint32_t slice_mask = 0, subslice_mask = 0; // 4 bits per slice on Gen9, 8 on ICL
    uint32_t subslices = 0, eus = 0;
    bool known = false; // the PRM of the platform tells how to read them
};

// verx10 90: SKL vol 2c FUSE2 and MIRROR_EU_DISABLE*, 110: ICL vol 2c MIRROR_GT_*; Gen8 leaves known false
Topology topology_decode(uint32_t verx10, const uint32_t (&raw)[4]);

} // namespace fb::gen8
