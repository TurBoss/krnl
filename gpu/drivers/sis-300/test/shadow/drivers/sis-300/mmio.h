// Register access of the SiS 300 and 6326 drivers in the host test: the emulated card
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/common/gpu_util.h"

namespace fb::sis300 {

inline void sis_mb() {}
uint32_t r32(uintptr_t mmio, uintptr_t off);
void w32(uintptr_t mmio, uintptr_t off, uint32_t v);
void w16(uintptr_t mmio, uintptr_t off, uint16_t v);
void w8(uintptr_t mmio, uintptr_t off, uint8_t v);

} // namespace fb::sis300
