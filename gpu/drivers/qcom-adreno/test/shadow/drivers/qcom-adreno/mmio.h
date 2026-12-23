// Qualcomm Adreno 7xx register access in the host test: routed to the GMU and GPU model
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

namespace fb::adreno {

uint32_t mmio_rd(volatile uint32_t* r);
void mmio_wr(volatile uint32_t* r, uint32_t v);

} // namespace fb::adreno
