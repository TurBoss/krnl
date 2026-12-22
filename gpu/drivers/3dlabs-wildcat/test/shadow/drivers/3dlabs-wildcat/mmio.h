// Register access of the Wildcat driver in the host test: the card model
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/common/gpu_util.h"

namespace fb::wildcat {

inline void wc_mb() {}
uint8_t r8(uintptr_t mmio, uintptr_t off);
uint32_t r32(uintptr_t mmio, uintptr_t off);
void w32(uintptr_t mmio, uintptr_t off, uint32_t v);
inline void w32_fast(uintptr_t mmio, uintptr_t off, uint32_t v) { w32(mmio, off, v); }

} // namespace fb::wildcat
