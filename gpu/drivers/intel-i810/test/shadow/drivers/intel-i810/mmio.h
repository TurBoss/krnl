// Register access and system memory of the i810 driver in the host test: the emulated card and host buffers
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "abi/ring.h"
#include "drivers/common/gpu_util.h"

namespace fb::i810 {

inline void i810_mb() {}
uint32_t r32(uintptr_t mmio, uintptr_t off);
void w32(uintptr_t mmio, uintptr_t off, uint32_t v);
uint16_t r16(uintptr_t mmio, uintptr_t off);
void w16(uintptr_t mmio, uintptr_t off, uint16_t v);
uint8_t r8(uintptr_t mmio, uintptr_t off);
void w8(uintptr_t mmio, uintptr_t off, uint8_t v);
bool sys_contig(abi::IoRing* ring, uint32_t bytes, uint64_t limit, uint64_t& pa, uintptr_t& va);
uint8_t* sys_pages(abi::IoRing* ring, uint32_t pages, uint64_t* bus, uint32_t& handle);
void sys_free(abi::IoRing* ring, uint32_t handle);

} // namespace fb::i810
