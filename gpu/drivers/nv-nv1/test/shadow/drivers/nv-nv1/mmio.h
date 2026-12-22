// Register and local memory access of the NV1 driver in the host test: the model of the card
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/common/gpu_util.h"

namespace fb::nv1 {

uint32_t r32(uintptr_t regs, uint32_t off);
void w32(uintptr_t regs, uint32_t off, uint32_t v);
uint32_t fb_r32(volatile uint32_t* fb, uint32_t off);
void fb_w32(volatile uint32_t* fb, uint32_t off, uint32_t v);

} // namespace fb::nv1
