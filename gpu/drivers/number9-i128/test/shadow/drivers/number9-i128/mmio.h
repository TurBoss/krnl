// Register access of the Revolution IV driver in the host test: the model of the card
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/common/gpu_util.h"

namespace fb::i128 {

uint32_t r32(uintptr_t regs, uintptr_t off);
void w32(uintptr_t regs, uintptr_t off, uint32_t v);

} // namespace fb::i128
