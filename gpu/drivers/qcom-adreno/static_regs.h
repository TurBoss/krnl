// Adreno 7xx static non-context registers written at the start of every submission
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/qcom-adreno/chip.h"
#include "drivers/qcom-adreno/pm4.h"

namespace fb::adreno::static_regs {

struct Write {
    uint32_t reg, value;
};

// The register list of the chip's family, nullptr with n = 0 for unknown chips
const Write* list(const ChipInfo& c, uint32_t& n);
// The list as type 4 writes, with the values the driver's layouts and shaders need
bool emit(pm4::Writer& o, const ChipInfo& c);

} // namespace fb::adreno::static_regs
