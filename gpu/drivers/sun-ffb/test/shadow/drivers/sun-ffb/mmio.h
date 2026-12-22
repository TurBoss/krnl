// Register and frame buffer access of the Sun FFB driver in the host test: the emulated board
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

namespace fb::ffb {

inline void io_mb() {}
uint32_t rd(uintptr_t a);
void wr(uintptr_t a, uint32_t v);
uint8_t rd8(uintptr_t a);
uint64_t rd64(uintptr_t a);
void wr64(uintptr_t a, uint64_t v);
inline void block_store(uintptr_t a, const uint32_t* w, bool swap) {
    for (uint32_t i = 0; i < 16; i += 2) wr64(a + i * 4u, uint64_t{w[swap ? i + 1 : i]} << 32 | w[swap ? i : i + 1]);
}
inline void block_load(uintptr_t a) { (void)rd64(a); }

} // namespace fb::ffb
