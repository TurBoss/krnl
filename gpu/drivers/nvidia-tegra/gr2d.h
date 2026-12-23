// NVIDIA Tegra20/30 2D engine: solid fills and copies, linear and 16x16 tiled surfaces
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/nvidia-tegra/device.h"

namespace fb::tegra {

// A surface in the device address space; tiled: 16 byte x 16 row tiles, pitch a multiple of 256 (handover 3f)
struct Surface {
    uint32_t iova = 0;
    uint32_t pitch = 0;
    uint32_t width = 0, height = 0;
    uint32_t cpp = 4; // 1, 2 or 4
    bool tiled = false;
};

namespace gr2d {
// Class 0x51 registers (word offsets) as libhost1x host1x-gr2d.c programs them
constexpr uint32_t kTrigger = 0x09, kCmdsel = 0x0c, kControlSecond = 0x1e, kControlMain = 0x1f, kRopFade = 0x20;
constexpr uint32_t kDstBase = 0x2b, kDstStride = 0x2e, kSrcBase = 0x31, kSrcStride = 0x33, kSrcFgColor = 0x35;
constexpr uint32_t kDstSize = 0x38, kSrcPos = 0x39, kDstPos = 0x3a, kTileMode = 0x46;
// controlmain
constexpr uint32_t kTurboFill = 1u << 2, kSrcSolid = 1u << 6, kXDir = 1u << 9, kYDir = 1u << 10, kYFlip = 1u << 14;
constexpr uint32_t kSrcSameDepth = 1u << 20;
constexpr uint32_t depth(uint32_t cpp) { return (cpp >> 1) << 16; }
// tilemode
constexpr uint32_t kSrcTiled = 1u << 0, kDstTiled = 1u << 20;
constexpr uint32_t kRopCopy = 0xcc;
} // namespace gr2d

bool surface_valid(const Surface& s);
// Appends the words of a fill / copy to s (no sync point); false on bad arguments or a full stream
bool gr2d_fill(Stream& s, const Surface& dst, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t color);
// Overlapping copies inside one surface run in the direction that reads before it writes
bool gr2d_copy(Stream& s, const Surface& dst, uint32_t dx, uint32_t dy, const Surface& src, uint32_t sx, uint32_t sy,
               uint32_t w, uint32_t h);

} // namespace fb::tegra
