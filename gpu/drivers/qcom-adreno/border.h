// Adreno 7xx border colour table entries
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include <stdint.h>

#include "abi/drm.h"

namespace fb::adreno::border {

constexpr uint32_t kEntryBytes = 128;
constexpr uint32_t kTableAlign = 128; // TPL1_*_BORDER_COLOR_BASE

// One entry: the colour (floats, or integers for integer formats, as bits) in every encoding the texture unit reads
bool entry(uint8_t out[kEntryBytes], abi::PipeFmt format, const uint32_t color[4]);

uint16_t float_to_half(float f);

} // namespace fb::adreno::border
