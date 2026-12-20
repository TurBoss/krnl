// PowerVR SGX535 USSE Compiler Internal Helpers
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/pvr-sgx/usse.h"

namespace pvr::sgx::detail {

inline UsseOperand reg(UsseBank bank, uint8_t num, uint8_t neg = 0u, uint8_t abs = 0u) {
    UsseOperand o{};
    o.bank = bank;
    o.num  = num;
    o.neg  = neg;
    o.abs  = abs;
    return o;
}

inline uint32_t f32_bits(float v) {
    return __builtin_bit_cast(uint32_t, v);
}

inline bool append_insn(CompiledFrag& f, const UsseInsn& in) {
    if (f.ninsns >= kMaxFragInsns) return false;
    if (in.dst.bank == kUsseTemp && static_cast<uint32_t>(in.dst.num) + 1u > f.ntemps) {
        f.ntemps = static_cast<uint32_t>(in.dst.num) + 1u;
    }
    return usse_encode(in, f.code[f.ninsns++]);
}

inline bool append_raw(CompiledFrag& f, uint64_t w) {
    if (f.ninsns >= kMaxFragInsns) return false;
    f.code[f.ninsns++] = w;
    return true;
}

// Emit final move or hardware blend epilogue from packed color in `src_bank:src_num` to `o0`.
inline bool emit_packed_epilogue(CompiledFrag& out, UsseBank src_bank, uint8_t src_num,
                          const BlendDesc& blend, uint32_t blend_const, uint8_t tmp_base) {
    const bool needs_blend_epilogue = blend.enable || (blend.mask != 0xFu);
    if (!needs_blend_epilogue) {
        UsseInsn mv{};
        mv.op = kUsseMov;
        mv.dst = reg(kUsseOut, 0u);
        mv.src[1] = reg(src_bank, src_num);
        mv.mask = 1u;
        mv.skipinv = 1u;
        mv.end = 1u;
        return append_insn(out, mv);
    }

    uint8_t src_temp = src_num;
    if (src_bank != kUsseTemp) {
        src_temp = tmp_base++;
        UsseInsn mv{};
        mv.op = kUsseMov;
        mv.dst = reg(kUsseTemp, src_temp);
        mv.src[1] = reg(src_bank, src_num);
        mv.mask = 1u;
        mv.skipinv = 1u;
        if (!append_insn(out, mv)) return false;
    }

    uint64_t bcode[kBlendMaxInsns]{};
    uint32_t bn = 0u, bused = 0u;
    if (!blend_build(blend, blend_const, src_temp, tmp_base, 8u, bcode, kBlendMaxInsns, bn, bused)) {
        return false;
    }
    for (uint32_t i = 0; i < bn; ++i) {
        if (!append_raw(out, bcode[i])) return false;
    }
    const uint32_t need_temps = static_cast<uint32_t>(tmp_base) + bused + 1u;
    if (need_temps > out.ntemps) out.ntemps = need_temps;
    return true;
}


} // namespace pvr::sgx::detail
