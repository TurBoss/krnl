// Register access of the R300 driver in the host test: the emulated card
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/common/gpu_util.h"

namespace fb::r300 {

inline void r300_mb() {}
uint32_t mmio_rd(uintptr_t mmio, uintptr_t off);
void mmio_wr(uintptr_t mmio, uintptr_t off, uint32_t v);

} // namespace fb::r300
