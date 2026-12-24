// Register access of the CRIME driver in the host test: the model of RE and GBE
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

namespace fb::crime {

uint32_t r32(uintptr_t base, uint32_t off);
void w32(uintptr_t base, uint32_t off, uint32_t v);
void w64(uintptr_t base, uint32_t off, uint64_t v);
inline void mb() {}

} // namespace fb::crime
