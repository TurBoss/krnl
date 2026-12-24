// Register, PCI configuration and delay access of the 3dfx driver in the host test: the emulated card
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/common/gpu_util.h"

namespace fb::voodoo {

inline void vd_mb() {}
uint32_t r32(uintptr_t mmio, uintptr_t off);
void w32(uintptr_t mmio, uintptr_t off, uint32_t v);
uint16_t r16(uintptr_t mmio, uintptr_t off);
void w16(uintptr_t mmio, uintptr_t off, uint16_t v);
uint32_t cfg_r32(abi::IoRing* ring, uint32_t bdf, uint16_t off);
void cfg_w32(abi::IoRing* ring, uint32_t bdf, uint16_t off, uint32_t v);
void delay_us(uint32_t us);

} // namespace fb::voodoo
