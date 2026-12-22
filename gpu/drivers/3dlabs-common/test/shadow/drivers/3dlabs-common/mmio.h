// Register access of the 3Dlabs drivers in the host test: the card model
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/common/gpu_util.h"

namespace fb::glint {

inline void mb() {}
uint32_t r32(uintptr_t mmio, uint32_t off);
void w32(uintptr_t mmio, uint32_t off, uint32_t v);

} // namespace fb::glint
