// Ingenic NAND: the kDevMapPlatformCall op of the kPlatformIngenicNand device
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

namespace abi {

enum IngenicNandCall : uint32_t {
    // arg[0] = 1 pulls WP# low, so that the chip refuses to program and erase, as the HAL leaves it; 0 lets it do so.
    kIngenicNandProtect = 1,
};

} // namespace abi
