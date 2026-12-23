// Qualcomm Adreno 7xx register access primitive; the host test shadows this header with its device model
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "common/hwio.h"

namespace fb::adreno {

inline uint32_t mmio_rd(volatile uint32_t* r) { return usr::mmio_le_r32(reinterpret_cast<uintptr_t>(r)); }
inline void mmio_wr(volatile uint32_t* r, uint32_t v) { usr::mmio_le_w32(reinterpret_cast<uintptr_t>(r), v); }

} // namespace fb::adreno
