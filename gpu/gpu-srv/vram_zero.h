// VRAM clearing of new buffer objects
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "drivers/fb_drv.h"

namespace gpusrv {

// No data from the previous owner: large BOs clear through the driver's queued GPU clear, others and refused ones
// with CPU stores through the aperture
inline void vram_zero(fb::FbDev* dev, uint64_t off, uint64_t bytes) {
    constexpr uint64_t kGpuMin = 64u * 1024u;
    if (bytes >= kGpuMin && dev->hw_vram_clear && dev->hw_vram_clear(dev, off, bytes)) return;
    volatile uint64_t* z = reinterpret_cast<volatile uint64_t*>(dev->pixels + off / 4u);
    for (uint64_t i = 0; i < bytes / 8; ++i) z[i] = 0;
}

} // namespace gpusrv
