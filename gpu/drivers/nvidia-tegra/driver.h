// NVIDIA Tegra20/30 GPU driver state shared by the display, 2D and 3D parts
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "abi/ring.h"
#include "drivers/nvidia-tegra/device.h"

namespace fb {
struct FbDev;
}

namespace fb::tegra {

// The FbDev video memory: system pages mapped contiguously in the device address space and for the CPU, so
// vram offsets of gpu-srv are surface addresses of every client (zero copy, no carveout)
struct Driver {
    abi::IoRing* ring = nullptr;
    Device dev;
    Bo vram;
    uint32_t iova(uint64_t vram_off) const { return vram.iova + static_cast<uint32_t>(vram_off); }
    uint8_t* cpu(uint64_t vram_off) const { return vram.cpu + vram_off; }
    bool gr3d_on = false; // 3D partition powered, clocks and resets set
    // Set by the 3D part: the buffer at vram_off is in the 16x16 tiled layout (render targets), with its pitch
    bool (*scanout_layout)(uint64_t vram_off, bool& tiled, uint32_t& pitch) = nullptr;
};
extern Driver g_drv;

// 3D engine on the FbDev: pipe hooks (gr3d draw, programs, render targets, textures)
void attach_gr3d(FbDev& fb, Driver& drv);

} // namespace fb::tegra
