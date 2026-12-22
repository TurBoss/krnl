// Register access of the Lynx3D driver
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/common/gpu_util.h"

namespace fb::lynx3d {

inline uint32_t r32(uintptr_t regs, uintptr_t off) { return mmio_r32(regs, off); }
inline void w16(uintptr_t regs, uintptr_t off, uint16_t v) { *reinterpret_cast<volatile uint16_t*>(regs + off) = abi::cpu_to_le16(v); }
inline void w32(uintptr_t regs, uintptr_t off, uint32_t v) { mmio_w32(regs, off, v); }

} // namespace fb::lynx3d
