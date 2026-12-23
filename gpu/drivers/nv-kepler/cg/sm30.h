// NVIDIA Kepler (SM30 / SM35) instruction forms that differ from Fermi SM20: scheduling words, TEXBAR, shared locks
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/nv-fermi/sm20.h"

namespace fb::kep::cg {

using nvf::Insn;
using nvf::kBadInsn;
using nvf::Pred;
using nvf::Reg;
using nvf::sm20::f;

// GK104 code is grouped by 0x40 bytes: one scheduling word, then 7 instructions (envytools fermi/cuda/isa.rst)
inline constexpr unsigned kGroup = 7;

// Scheduling byte per instruction (isa.rst "scheduling data", NAK calc_instr_sched): wait n + 1 cycles before the
// next issue, 0x40 instead of 0x20 after an attribute store, 0xc2 for TEXBAR, 0x00 at JOIN; the hardware still
// checks register hazards, so the values only cost or gain issue cycles
[[nodiscard]] constexpr uint8_t sched_wait(unsigned cycles, bool after_ast) {
    const unsigned n = cycles < 1 ? 0 : cycles > 32 ? 31 : cycles - 1;
    return static_cast<uint8_t>((after_ast ? 0x40 : 0x20) | n);
}
inline constexpr uint8_t kSchedTexbar = 0xc2, kSchedJoin = 0x00;

// envydis gf100.c "sched": 0x7 in bits 0..3, 0x2 in 60..63, byte i at 4 + 8 i
[[nodiscard]] constexpr Insn sched_sm30(const uint8_t (&v)[kGroup]) {
    Insn w = 0x2000000000000007ull;
    for (unsigned i = 0; i < kGroup; ++i) w |= Insn{v[i]} << (4 + 8 * i);
    return w;
}

// emitTEXBAR (nv50_ir_emit_nvc0.cpp): wait until at most n texture results are outstanding (bits 26..31)
[[nodiscard]] constexpr Insn texbar(uint8_t n) {
    using namespace nvf::sm20;
    if (n > 63) return kBadInsn;
    return base(Unit::kTex, 0x3c) | f(0xf, 5) | f(n, 26);
}

// GK104 PDSTL: predicate bits 0..1 at 8..9, bit 2 at 58 (envydis gf100.c pdstl_bf, Mesa setPDSTL)
[[nodiscard]] constexpr Insn pdstl(Pred p) { return f(p.n & 3u, 8) | f(p.n >> 2, 58); }

// ld lock b32 (envydis 0xa8...05, Mesa emitLOAD NV50_IR_SUBOP_LOAD_LOCKED): d = s[addr + off], pd = lock taken
[[nodiscard]] constexpr Insn ld_lock(Reg d, Pred pd, Reg addr, uint32_t off) {
    using namespace nvf::sm20;
    if (!valid(d) || !valid(addr) || pd.n > 7 || off > 0xffffff || (off & 3)) return kBadInsn;
    return base(Unit::kMem, 0x2a) | f(uint8_t(nvf::MemType::kB32), 5) | reg(d, 14) | reg(addr, 20) | f(off, 26) | pdstl(pd);
}

// st unlock b32 (envydis 0xb8...05, Mesa emitSTORE NV50_IR_SUBOP_STORE_UNLOCKED): s[addr + off] = data, unlocks;
// pd = store done (it can fail)
[[nodiscard]] constexpr Insn st_unlock(Pred pd, Reg addr, uint32_t off, Reg data) {
    using namespace nvf::sm20;
    if (!valid(data) || !valid(addr) || pd.n > 7 || off > 0xffffff || (off & 3)) return kBadInsn;
    return base(Unit::kMem, 0x2e) | f(uint8_t(nvf::MemType::kB32), 5) | reg(data, 14) | reg(addr, 20) | f(off, 26) |
           pdstl(pd);
}

// Texture ops (unit 6: TEX, TLD, TLD4, TMML, TXD, TXQ) take a texture handle: word `index` of the constant buffer
// that SET_BINDLESS_TEXTURE selects (bits 32..39), the sampler field stays 0 (NVC0LoweringPass::handleTEX texBindBase)
[[nodiscard]] constexpr bool is_tex(Insn w) {
    const unsigned opc = unsigned(w >> 58);
    return (w & 7) == 6 && opc >= 0x20 && opc < 0x3c;
}
[[nodiscard]] constexpr Insn tex_handle(Insn w, unsigned index) {
    if (index > 0xff) return kBadInsn;
    return (w & ~(Insn{0x1fff} << 32)) | Insn{index} << 32;
}

} // namespace fb::kep::cg
