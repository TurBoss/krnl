// Register access of the Savage driver in the host test: the emulated card
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/common/gpu_util.h"

namespace fb::savage {

inline void sav_mb() {}
uint32_t r32(uintptr_t mmio, uintptr_t off);
void w32(uintptr_t mmio, uintptr_t off, uint32_t v);
void bci_w32(uintptr_t mmio, uintptr_t off, uint32_t v);
void w16(uintptr_t mmio, uintptr_t off, uint16_t v);

} // namespace fb::savage
