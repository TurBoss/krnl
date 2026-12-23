// Intel Gen8 to Gen11 logical ring context: the ring context at the start of the register state page
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// BDW vol 7 and SKL vol 7 Register State Context, SKL vol 3 copy engine Ring Context, ICL vol 9 Register State
// Context ICL. Five cache lines of MI_LOAD_REGISTER_IMM, the same dword positions on all of them.

#pragma once

#include <stdint.h>

namespace fb::gen8 {

inline constexpr uint32_t kRingCtxDwords = 0x50;
// Dword index of the value of each register in the ring context
inline constexpr uint32_t kCtxControl = 0x03, kCtxHead = 0x05, kCtxTail = 0x07, kCtxStart = 0x09, kCtxCtl = 0x0b;
inline constexpr uint32_t kCtxTimestamp = 0x23, kCtxPdp0Udw = 0x31, kCtxPdp0Ldw = 0x33, kCtxPwrClk = 0x43;

struct RingCtx {
    uint32_t base = 0;     // engine registers
    bool render = false, icl = false, gen9 = false;
    uint64_t ring = 0;     // GGTT address
    uint32_t ring_bytes = 0;
    uint64_t pml4 = 0;     // bus address of the PPGTT root
};

// Writes the LRI headers, register offsets and values into regs[0, kRingCtxDwords); the image starts unrestored.
void ring_context(uint32_t* regs, const RingCtx& c);

} // namespace fb::gen8
