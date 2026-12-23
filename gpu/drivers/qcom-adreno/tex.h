// Adreno 7xx texture and sampler state of a shader stage
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include <stdint.h>

#include "drivers/qcom-adreno/pm4.h"

namespace fb::adreno::tex {

enum class Stage : uint8_t { kVs, kHs, kDs, kGs, kFs, kCs };

constexpr uint32_t kMaxTextures = 0xff; // SP_xS_TSIZE
constexpr uint32_t kMaxSamplers = 0x3ff; // CP_LOAD_STATE6 units
constexpr uint32_t kSamplerAlign = 16, kTextureAlign = 64;

// Points the stage at its descriptor tables (desc::image/buffer entries of 64 bytes, desc::sampler entries of 16
// bytes) and preloads them. With textures there must be a sampler table of at least one entry.
bool emit(pm4::Writer& o, Stage s, uint64_t textures, uint32_t ntex, uint64_t samplers, uint32_t nsamp);

} // namespace fb::adreno::tex
