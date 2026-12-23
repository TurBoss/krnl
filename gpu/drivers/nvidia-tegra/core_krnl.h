// NVIDIA Tegra20/30 driver bring-up on krnl: blocks, clocks, address space, channels, video memory
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/nvidia-tegra/driver.h"

namespace fb::tegra {

// Maps host1x, CAR, PMC and MC, takes host1x and gr2d out of reset; drv starts out default constructed (g_drv)
bool core_map(abi::IoRing& ring, bool t30, Driver& drv);
// SMMU/GART, channels and vram_bytes of video memory (after display_probe: the bootloader scans out physical memory)
bool core_start(Driver& drv, uint32_t vram_bytes);

} // namespace fb::tegra
