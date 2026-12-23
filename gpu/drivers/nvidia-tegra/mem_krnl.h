// NVIDIA Tegra20/30 driver on krnl: register access, system pages, block mapping
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "abi/platform.h"
#include "abi/ring.h"
#include "drivers/nvidia-tegra/device.h"

namespace fb::tegra {

// Register hooks onto mapped MMIO, delays from the ring's clock
void krnl_io_install(abi::IoRing& ring);
// 32-bit reachable system pages, mapped write-combining
PageSource krnl_pages(abi::IoRing& ring);
TableAlloc krnl_tables(abi::IoRing& ring);
// The kPlatformTegra block "nvidia,tegra{20,30}-<suffix>" (first instance), mapped by the kernel
bool find_block(abi::IoRing& ring, const char* suffix, bool t30, abi::PlatformDevInfo& out);

} // namespace fb::tegra
