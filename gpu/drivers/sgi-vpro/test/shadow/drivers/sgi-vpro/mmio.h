// Register access of the VPro driver in the host test: the model of the board
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

namespace fb::vpro {

uint32_t r32(uintptr_t base, uint32_t off);
void w32(uintptr_t base, uint32_t off, uint32_t v);
void w64(uintptr_t base, uint32_t off, uint64_t v);

} // namespace fb::vpro
