// NVIDIA Tegra20/30 surface layouts of the 2D engine, render targets and display
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

namespace fb::tegra {

// 16 byte x 16 row tiles stored after each other in bands of 16 rows; pitch a multiple of 256 (handover 3f)
constexpr uint32_t kTileBytes = 16u, kTileRows = 16u, kTiledPitchAlign = 256u;
constexpr uint32_t tiled_offset(uint32_t pitch, uint32_t xb, uint32_t y) {
    return (y / kTileRows) * kTileRows * pitch + (xb / kTileBytes) * (kTileBytes * kTileRows) +
           (y % kTileRows) * kTileBytes + xb % kTileBytes;
}
constexpr uint32_t align_up(uint32_t v, uint32_t a) { return (v + a - 1u) / a * a; }
// Bytes of a surface: tiled ones cover whole bands
constexpr uint32_t surface_bytes(uint32_t pitch, uint32_t height, bool tiled) {
    return pitch * (tiled ? align_up(height, kTileRows) : height);
}

} // namespace fb::tegra
