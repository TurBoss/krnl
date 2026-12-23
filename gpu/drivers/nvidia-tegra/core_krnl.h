// NVIDIA Tegra20/30 driver bring-up on krnl: blocks, clocks, address space, channels, video memory
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/nvidia-tegra/driver.h"

namespace fb::tegra {

// Maps host1x, CAR, PMC and MC, takes host1x and gr2d out of reset, sets up the SMMU/GART, the channels and
// vram_bytes of video memory; drv starts out default constructed (g_drv)
bool core_init(abi::IoRing& ring, bool t30, uint32_t vram_bytes, Driver& drv);

} // namespace fb::tegra
