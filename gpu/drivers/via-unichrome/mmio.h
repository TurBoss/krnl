// Register access of VIA UniChrome: BAR 1, little-endian on any host
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/common/gpu_util.h"

namespace fb::unichrome {

inline void uc_mb() { __atomic_thread_fence(__ATOMIC_SEQ_CST); }
inline uint32_t r32(uintptr_t mmio, uintptr_t off) { return mmio_r32(mmio, off); }
inline void w32(uintptr_t mmio, uintptr_t off, uint32_t v) { mmio_w32(mmio, off, v); }

} // namespace fb::unichrome
