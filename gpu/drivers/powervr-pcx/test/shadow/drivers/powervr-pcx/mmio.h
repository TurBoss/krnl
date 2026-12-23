// Register access, DMA memory, interrupt waits and time of the PCX2 driver in the host test: the model of the card
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "common/ring_client.h"
#include "drivers/common/gpu_util.h"

namespace fb::pcx {

uint32_t rd(uintptr_t regs, uint32_t idx);
void wr(uintptr_t regs, uint32_t idx, uint32_t v);
bool dma_alloc(abi::IoRing* io, uint32_t bytes, bool isa, uint64_t limit, uint64_t& bus, uint8_t*& va);
void dma_free(abi::IoRing* io, uint8_t* va, uint32_t bytes);
void irq_wait(abi::IoRing* io, uint32_t irq, uint32_t ms);
uint64_t now_us(abi::IoRing* io);
void sleep_ms(abi::IoRing* io, uint32_t ms);

} // namespace fb::pcx
