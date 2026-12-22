// Register access of the UniChrome driver in the host test: the emulated card
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/common/gpu_util.h"

namespace fb::unichrome {

inline void uc_mb() {}
uint32_t r32(uintptr_t mmio, uintptr_t off);
void w32(uintptr_t mmio, uintptr_t off, uint32_t v);

} // namespace fb::unichrome
