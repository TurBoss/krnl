// Register and frame buffer access of the TGA driver in the host test: the model of the card
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/common/gpu_util.h"

namespace fb::tga {

uint32_t r32(uintptr_t base, uintptr_t off);
void w32(uintptr_t base, uintptr_t off, uint32_t v);
inline void w64(uintptr_t base, uintptr_t off, uint32_t lo, uint32_t hi) { w32(base, off, lo), w32(base, off + 4, hi); }

} // namespace fb::tga
