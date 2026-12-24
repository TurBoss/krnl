// Register access of the SGI O2 CRIME: big-endian, 64-bit stores to the 64-bit registers of the rendering engine
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "abi/endian.h"
#include <stdint.h>

namespace fb::crime {

inline uint32_t r32(uintptr_t base, uint32_t off) { return abi::be32_to_cpu(*reinterpret_cast<volatile uint32_t*>(base + off)); }
inline void w32(uintptr_t base, uint32_t off, uint32_t v) { *reinterpret_cast<volatile uint32_t*>(base + off) = abi::cpu_to_be32(v); }
inline void w64(uintptr_t base, uint32_t off, uint64_t v) { *reinterpret_cast<volatile uint64_t*>(base + off) = abi::cpu_to_be64(v); }
inline void mb() { __atomic_thread_fence(__ATOMIC_SEQ_CST); }

} // namespace fb::crime
