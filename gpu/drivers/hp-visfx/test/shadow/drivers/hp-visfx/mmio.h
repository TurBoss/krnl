// Register access of the VISUALIZE-FX driver in the host test: the model of the card
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

namespace fb::visfx {

bool wide_stores(); // the test runs both FIFO accountings
uint8_t r8(uintptr_t base, uintptr_t off);
uint32_t r32(uintptr_t base, uintptr_t off);
void w32(uintptr_t base, uintptr_t off, uint32_t v);
void w64(uintptr_t base, uintptr_t off, uint32_t first, uint32_t second);

} // namespace fb::visfx
