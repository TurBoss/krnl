// NVIDIA Kepler SM35 (GK110, GK110B, GK208, GK208B) instruction re-encoder from final GK104 words
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/nv-kepler/cg/sm30.h"

namespace fb::kep::cg {

// GK110 word for one final GK104 word (registers, immediates, branch offsets and texture handles filled in), or
// kBadInsn for a word it does not know or cannot encode exactly. Field layouts: envydis gk110.c, Mesa
// nv50_ir_emit_gk110.cpp where envydis does not decode a field (cited per form in sm35.cc).
[[nodiscard]] Insn sm35_encode(Insn w);

// envydis gk110.c tabc "sched": 0x2 in bits 58..63, type 0 in bits 0..1, byte i at 2 + 8 i; the bytes mean the same
// as on GK104 (Mesa calculateSchedDataNVC0 serves both)
[[nodiscard]] constexpr Insn sched_sm35(const uint8_t (&v)[kGroup]) {
    Insn w = 0x0800000000000000ull;
    for (unsigned i = 0; i < kGroup; ++i) w |= Insn{v[i]} << (2 + 8 * i);
    return w;
}

} // namespace fb::kep::cg
