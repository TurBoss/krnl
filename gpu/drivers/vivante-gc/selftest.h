// Vivante GC start-up test of the ring, MMU, events and resolve engine
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/vivante-gc/batch.h"

namespace fb::viv {

// A clear, a fast clear through the tile status and copies between layouts, checked by the CPU
bool selftest(Device& d, Batch& b);

} // namespace fb::viv
