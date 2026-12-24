// Register access, system pages and the GART of the i740 driver in the host test: the model and host memory
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "abi/ring.h"
#include "drivers/common/agp.h"
#include "drivers/common/gpu_util.h"

namespace fb::i740 {

inline void i740_mb() {}
uint8_t r8(uintptr_t mmio, uintptr_t off);
void w8(uintptr_t mmio, uintptr_t off, uint8_t v);
uint32_t r32(uintptr_t mmio, uintptr_t off);
void w32(uintptr_t mmio, uintptr_t off, uint32_t v);
uint8_t* sys_pages(abi::IoRing* ring, uint32_t pages, uint64_t* bus, uint32_t& handle);
void sys_free(abi::IoRing* ring, uint32_t handle);
bool gart_open(abi::IoRing* ring, uint32_t bdf, agp::AgpBridge& b);
void gart_close(abi::IoRing* ring, agp::AgpBridge& b);
bool gart_bind(abi::IoRing* ring, const agp::AgpBridge& b, uint32_t page, uint32_t shm, uint32_t n);
void gart_unbind(abi::IoRing* ring, const agp::AgpBridge& b, uint32_t page, uint32_t n);

} // namespace fb::i740
