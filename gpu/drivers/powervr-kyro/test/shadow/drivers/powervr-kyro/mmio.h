// Register, PCI configuration and time access of the KYRO driver in the host test: the model of the card
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "common/ring_client.h"
#include "drivers/common/gpu_util.h"
#include "core/i2c.h"

namespace fb::kyro {

uint32_t r32(uintptr_t regs, uint32_t off);
void w32(uintptr_t regs, uint32_t off, uint32_t v);
uint16_t r16(uintptr_t regs, uint32_t off);
void w16(uintptr_t regs, uint32_t off, uint16_t v);
void cfg_w16(abi::IoRing* ring, uint32_t bdf, uint16_t off, uint16_t v);
uint64_t now_us(abi::IoRing* ring);
void sleep_ms(abi::IoRing* ring, uint32_t ms);
void delay_us(abi::IoRing* ring, uint32_t us);

} // namespace fb::kyro
