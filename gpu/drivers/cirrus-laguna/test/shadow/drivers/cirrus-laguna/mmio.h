// Register access of the CL-GD5465 driver in the host test: the model of the card
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/common/gpu_util.h"

namespace fb::laguna {

uint8_t r8(uintptr_t mmio, uintptr_t off);
uint16_t r16(uintptr_t mmio, uintptr_t off);
uint32_t r32(uintptr_t mmio, uintptr_t off);
void w8(uintptr_t mmio, uintptr_t off, uint8_t v);
void w16(uintptr_t mmio, uintptr_t off, uint16_t v);
void w32(uintptr_t mmio, uintptr_t off, uint32_t v);

} // namespace fb::laguna
