// GPU hardware capability flags and limits definitions
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

namespace gpu::core {

// Hardware capability tiers (vintage fixed-function rasterizer -> modern programmable GPU).
enum class GpuTier : uint8_t {
    kTier0SwRast      = 0, // Dumb linear framebuffer (boot-fb, bochs-vbe, mem-fb)
    kTier1HwRast      = 1, // Vintage HW 2D/3D rasterizer, CPU T&L (Matrox G400, 3dfx, Rage128)
    kTier2HwTnl       = 2, // HW fixed-function T&L + texture combiners (NV10/20, R100/200)
    kTier3Programmable = 3, // Full programmable vertex/fragment shaders + VBOs (VirGL, Vulkan-class)
};

// Feature capability bitmask reported by every GpuDriver backend.
constexpr uint32_t kCap2dBlit        = 1u << 0;
constexpr uint32_t kCapHw3dRast      = 1u << 1;
constexpr uint32_t kCapHwZ16         = 1u << 2;
constexpr uint32_t kCapHwZ24         = 1u << 3;
constexpr uint32_t kCapHwTexture     = 1u << 4;
constexpr uint32_t kCapHwTnl         = 1u << 5;
constexpr uint32_t kCapHwShaders     = 1u << 6;
constexpr uint32_t kCapPageFlipVsync = 1u << 7;
constexpr uint32_t kCapAsyncFence    = 1u << 8;

struct GpuCaps {
    const char* name = "unknown";
    GpuTier     tier = GpuTier::kTier0SwRast;
    uint32_t    flags = 0u;
    uint32_t    max_tex_dim = 256u;
    uint32_t    max_color_attachments = 1u;
    uint32_t    vram_bytes = 0u;
};

} // namespace gpu::core
