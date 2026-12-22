// Register access of the Trident 3DImage driver
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/common/gpu_util.h"

namespace fb::trident {

inline uint32_t r32(uintptr_t mmio, uintptr_t off) { return mmio_r32(mmio, off); }
inline void w32(uintptr_t mmio, uintptr_t off, uint32_t v) { mmio_w32(mmio, off, v); }
inline void mb() { __atomic_thread_fence(__ATOMIC_SEQ_CST); }

} // namespace fb::trident
