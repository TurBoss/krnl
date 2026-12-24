// Register access of the Matrox driver in the host test: the emulated card
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "abi/ring.h"
#include "drivers/common/gpu_util.h"

namespace fb::mga {

inline void mga_mb() {}
uint8_t r8(uintptr_t mmio, uintptr_t off);
uint32_t r32(uintptr_t mmio, uintptr_t off);
void w8(uintptr_t mmio, uintptr_t off, uint8_t v);
void w32(uintptr_t mmio, uintptr_t off, uint32_t v);
inline void w32_fast(uintptr_t mmio, uintptr_t off, uint32_t v) { w32(mmio, off, v); }
void mga_udelay(uint32_t us);
void mga_msleep(abi::IoRing* ring, uint32_t ms);
uint64_t mga_now_us();
uint16_t vr16(volatile void* fb, size_t off);
void vw16(volatile void* fb, size_t off, uint16_t v);
uint32_t vr32(volatile void* fb, size_t off);
void vw32(volatile void* fb, size_t off, uint32_t v);

} // namespace fb::mga
