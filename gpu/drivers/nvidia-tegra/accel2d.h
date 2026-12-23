// NVIDIA Tegra20/30 2D engine behind the FbDev fill and copy hooks
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/nvidia-tegra/driver.h"

namespace fb::tegra {

// Sets hw_fill_rect, hw_blit_2d, hw_fill_area, hw_copy_area, hw_flush and hw_wait_idle; 2D work is batched until a
// flush, a wait or a full chunk
void attach_2d(FbDev& fb, Driver& drv);
// Submits the open 2D batch and waits for it (for the 3D part's flush/wait hooks and CPU access)
bool gr2d_idle(Driver& drv);
// Submits the open 2D batch; the gr2d sync point value it completes at
uint32_t gr2d_flush(Driver& drv);

} // namespace fb::tegra
