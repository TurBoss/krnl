// Register access of the CL-GD5465 driver
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/common/gpu_util.h"

namespace fb::laguna {

inline uint8_t r8(uintptr_t mmio, uintptr_t off) { return *reinterpret_cast<volatile uint8_t*>(mmio + off); }
inline uint16_t r16(uintptr_t mmio, uintptr_t off) { return abi::le16_to_cpu(*reinterpret_cast<volatile uint16_t*>(mmio + off)); }
inline uint32_t r32(uintptr_t mmio, uintptr_t off) { return mmio_r32(mmio, off); }
inline void w8(uintptr_t mmio, uintptr_t off, uint8_t v) { *reinterpret_cast<volatile uint8_t*>(mmio + off) = v; }
inline void w16(uintptr_t mmio, uintptr_t off, uint16_t v) { *reinterpret_cast<volatile uint16_t*>(mmio + off) = abi::cpu_to_le16(v); }
inline void w32(uintptr_t mmio, uintptr_t off, uint32_t v) { mmio_w32(mmio, off, v); }

} // namespace fb::laguna
