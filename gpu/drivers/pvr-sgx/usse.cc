// PowerVR SGX535 USSE Instruction Encoder & Fragment Shader Compiler
// Ported 1:1 from usse_isa.c and usse_cg.c of the open-source SGX535 driver.
// Completely bus-, display-, and OS-agnostic (freestanding C++20).
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/pvr-sgx/usse.h"

namespace pvr::sgx {
namespace {

constexpr uint8_t kSrcBankCode[kUsseBankCount] = { 0u, 1u, 2u, 3u, 5u, 6u, 7u, 4u };
constexpr uint8_t kDstBankCode[kUsseBankCount] = { 0u, 1u, 2u, 4u, 5u, 0xFFu, 7u, 3u };
constexpr uint8_t kSmpS0Code[kUsseBankCount]   = { 0u, 2u, 1u, 3u, 0xFFu, 0xFFu, 0xFFu, 0xFFu };
constexpr uint8_t kBwGrp[7] = { 0x0Au, 0x0Au, 0x0Bu, 0x0Cu, 0x0Du, 0x0Du, 0x0Cu };
constexpr uint8_t kBwOp2[7] = { 0u, 1u, 0u, 0u, 0u, 1u, 1u };
constexpr uint8_t kMovcDtype[5] = { 4u, 1u, 2u, 3u, 5u };

inline void putf(uint32_t& w, uint32_t hi, uint32_t lo, uint32_t v) {
    const uint32_t m = (hi - lo == 31u) ? 0xFFFFFFFFu : (((1u << (hi - lo + 1u)) - 1u) << lo);
    w = (w & ~m) | ((v << lo) & m);
}

inline bool is_bitwise(uint8_t op) {
    return op >= kUsseAnd && op <= kUsseRol;
}

inline bool alu_group(uint8_t op, uint32_t& grp, uint32_t& sub, uint32_t& src_mask) {
    switch (op) {
        case kUsseMad:    grp = 0x00u; sub = 0u; src_mask = 0x7u; return true;
        case kUsseAdm:    grp = 0x00u; sub = 1u; src_mask = 0x7u; return true;
        case kUsseMsa:    grp = 0x00u; sub = 2u; src_mask = 0x7u; return true;
        case kUsseSubFlr: grp = 0x00u; sub = 3u; src_mask = 0x6u; return true;
        case kUsseRcp:    grp = 0x01u; sub = 0u; src_mask = 0x2u; return true;
        case kUsseRsq:    grp = 0x01u; sub = 1u; src_mask = 0x2u; return true;
        case kUsseLog:    grp = 0x01u; sub = 2u; src_mask = 0x2u; return true;
        case kUsseExp:    grp = 0x01u; sub = 3u; src_mask = 0x2u; return true;
        case kUsseDp:     grp = 0x02u; sub = 0u; src_mask = 0x6u; return true;
        case kUsseMin:    grp = 0x03u; sub = 0u; src_mask = 0x6u; return true;
        case kUsseMax:    grp = 0x03u; sub = 1u; src_mask = 0x6u; return true;
        case kUsseDsx:    grp = 0x04u; sub = 0u; src_mask = 0x6u; return true;
        case kUsseDsy:    grp = 0x04u; sub = 1u; src_mask = 0x6u; return true;
        default:          return false;
    }
}

inline bool chk_num(uint8_t bank, uint8_t num) {
    if (bank >= kUsseBankCount) return false;
    const uint32_t max_n = (bank == kUsseTemp) ? 123u : 127u;
    return num <= max_n;
}

inline bool enc_dst(uint32_t& w0, uint32_t& w1, const UsseOperand& d) {
    if (d.bank >= kUsseBankCount || kDstBankCode[d.bank] == 0xFFu) return false;
    if (!chk_num(d.bank, d.num)) return false;
    const uint32_t code = kDstBankCode[d.bank];
    putf(w0, 27u, 21u, d.num);
    putf(w1, 1u, 0u, code & 3u);
    putf(w1, 19u, 19u, code >> 2);
    return true;
}

inline bool enc_src(uint32_t& w0, uint32_t& w1, uint32_t slot, const UsseOperand& s) {
    if (!chk_num(s.bank, s.num)) return false;
    const uint32_t code = kSrcBankCode[s.bank];
    if (slot == 0u) {
        uint32_t num = s.num;
        if (s.bank == kUsseInternal) {
            if (s.num > 3u) return false;
            num = s.num + 124u;
        } else if (s.bank != kUsseTemp && s.bank != kUssePa) {
            return false;
        }
        putf(w0, 20u, 14u, num);
        putf(w1, 2u, 2u, s.bank == kUssePa ? 1u : 0u);
        putf(w1, 7u, 7u, s.neg);
        putf(w1, 8u, 8u, s.abs);
        return true;
    }
    if (slot == 1u) {
        putf(w0, 13u, 7u, s.num);
        putf(w0, 31u, 30u, code & 3u);
        putf(w1, 17u, 17u, code >> 2);
        putf(w1, 5u, 5u, s.neg);
        putf(w1, 6u, 6u, s.abs);
        return true;
    }
    putf(w0, 6u, 0u, s.num);
    putf(w0, 29u, 28u, code & 3u);
    putf(w1, 16u, 16u, code >> 2);
    putf(w1, 3u, 3u, s.neg);
    putf(w1, 4u, 4u, s.abs);
    return true;
}

inline bool enc_rep(uint32_t& w1, const UsseInsn& in) {
    if (in.repeat) {
        if (in.repeat > 16u) return false;
        putf(w1, 21u, 21u, 1u);
        putf(w1, 15u, 12u, static_cast<uint32_t>(in.repeat - 1u));
    } else {
        if (in.mask > 0xFu) return false;
        putf(w1, 15u, 12u, in.mask);
    }
    return true;
}

inline void enc_common(uint32_t& w1, const UsseInsn& in) {
    putf(w1, 11u, 11u, in.nosched);
    putf(w1, 18u, 18u, in.end);
    putf(w1, 20u, 20u, in.syncstart);
    putf(w1, 23u, 23u, in.skipinv);
    putf(w1, 26u, 24u, in.pred);
}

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
    return usse_encode(in, f.code[f.ninsns++]);
}

inline bool append_raw(CompiledFrag& f, uint64_t w) {
    if (f.ninsns >= kMaxFragInsns) return false;
    f.code[f.ninsns++] = w;
    return true;
}

// Emit final move or hardware blend epilogue from packed color in `src_bank:src_num` to `o0`.
bool emit_packed_epilogue(CompiledFrag& out, UsseBank src_bank, uint8_t src_num,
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

// Emit 8-bit packed channel-wise multiply: dst = s1 * s2 (via SOPWM: sel1=SRC2, sel2=ZERO).
inline bool emit_packed_modulate(CompiledFrag& out, UsseBank dbank, uint8_t dnum,
                                 UsseBank b1, uint8_t n1, UsseBank b2, uint8_t n2, bool end) {
    UsseInsn s{};
    s.op = kUsseSopwm;
    s.dst = reg(dbank, dnum);
    s.src[1] = reg(b1, n1);
    s.src[2] = reg(b2, n2);
    s.sop_sel1 = kUsseSopSrc2;
    s.sop_sel2 = kUsseSopZero;
    s.sop_cop = kUsseSopAdd;
    s.sop_aop = kUsseSopAdd;
    s.sop_wmask = 0xFu;
    s.skipinv = 1u;
    s.end = end ? 1u : 0u;
    return append_insn(out, s);
}

// Emit pack of 4 floats (r[base+0..3] = R,G,B,A) into packed 8888 register (BGRA or RGBA).
bool emit_pack_f32_to_u8(CompiledFrag& out, UsseBank dbank, uint8_t dnum,
                         uint8_t fbase, bool dst_rgba, bool end) {
    // Byte positions in 32-bit LE word:
    // BGRA8888 (kFmt8888): byte 0 = B (ch 2), byte 1 = G (ch 1), byte 2 = R (ch 0), byte 3 = A (ch 3)
    // RGBA8888 (kFmtBgr8888): byte 0 = R (ch 0), byte 1 = G (ch 1), byte 2 = B (ch 2), byte 3 = A (ch 3)
    const uint8_t ch_for_byte[4] = {
        static_cast<uint8_t>(dst_rgba ? 0u : 2u),
        1u,
        static_cast<uint8_t>(dst_rgba ? 2u : 0u),
        3u
    };
    for (uint32_t b = 0; b < 4u; ++b) {
        UsseInsn pk{};
        pk.op = kUssePckU8F32;
        pk.dst = reg(dbank, dnum);
        pk.src[1] = reg(kUsseTemp, static_cast<uint8_t>(fbase + ch_for_byte[b]));
        pk.src[2] = pk.src[1];
        pk.bytemask = static_cast<uint8_t>(1u << b);
        pk.scale = 1u;
        pk.mask = 1u;
        pk.skipinv = 1u;
        pk.end = (end && b == 3u) ? 1u : 0u;
        if (!append_insn(out, pk)) return false;
    }
    return true;
}

// Emit unpack of packed BGRA8888 primary attribute `pa[pa_num]` into 4 floats `r[fbase+0..3]` (R,G,B,A).
bool emit_unpack_u8_to_f32(CompiledFrag& out, uint8_t fbase, uint8_t pa_num, bool src_rgba) {
    const uint8_t byte_for_ch[4] = {
        static_cast<uint8_t>(src_rgba ? 0u : 2u),
        1u,
        static_cast<uint8_t>(src_rgba ? 2u : 0u),
        3u
    };
    for (uint32_t c = 0; c < 4u; ++c) {
        UsseInsn up{};
        up.op = kUsseUnpckF32U8;
        up.dst = reg(kUsseTemp, static_cast<uint8_t>(fbase + c));
        up.src[1] = reg(kUssePa, pa_num);
        up.src[1].comp = byte_for_ch[c];
        up.src[2] = up.src[1];
        up.bytemask = 0xFu;
        up.scale = 1u;
        up.mask = 1u;
        up.skipinv = 1u;
        if (!append_insn(out, up)) return false;
    }
    return true;
}

} // namespace

bool usse_encode(const UsseInsn& in, uint64_t& out) {
    uint32_t w0 = 0u, w1 = 0u;
    if (in.op >= kUsseOpCount) return false;
    if (in.op == kUsseRaw) {
        out = (static_cast<uint64_t>(in.raw_w1) << 32) | in.imm;
        return true;
    }

    uint32_t grp = 0u, sub = 0u, src_mask = 0u;
    if (alu_group(in.op, grp, sub, src_mask)) {
        putf(w1, 31u, 27u, grp);
        putf(w1, 10u, 9u, sub);
        if (!enc_dst(w0, w1, in.dst) || !enc_rep(w1, in)) return false;
        for (uint32_t i = 0; i < 3u; ++i) {
            if ((src_mask >> i) & 1u) {
                if (!enc_src(w0, w1, i, in.src[i])) return false;
            }
        }
        enc_common(w1, in);
        out = (static_cast<uint64_t>(w1) << 32) | w0;
        return true;
    }

    if (is_bitwise(in.op)) {
        const uint32_t k = static_cast<uint32_t>(in.op - kUsseAnd);
        if (!enc_dst(w0, w1, in.dst) || !enc_rep(w1, in) ||
            !enc_src(w0, w1, 1u, in.src[1]) || !enc_src(w0, w1, 2u, in.src[2])) {
            return false;
        }
        putf(w1, 11u, 11u, in.src[2].inv);
        putf(w1, 31u, 27u, kBwGrp[k]);
        putf(w1, 3u, 3u, kBwOp2[k]);
        putf(w1, 18u, 18u, in.end);
        putf(w1, 20u, 20u, in.syncstart);
        putf(w1, 23u, 23u, in.skipinv);
        putf(w1, 26u, 24u, in.pred);
        out = (static_cast<uint64_t>(w1) << 32) | w0;
        return true;
    }

    switch (in.op) {
        case kUsseSopwm: {
            static constexpr int8_t kSpred[8] = { 0, 1, 2, -1, -1, 3, -1, -1 };
            if (in.repeat || in.syncstart || in.pred > 7u || kSpred[in.pred] < 0) return false;
            putf(w1, 31u, 27u, 0x12u);
            if (!enc_dst(w0, w1, in.dst) ||
                !enc_src(w0, w1, 1u, in.src[1]) ||
                !enc_src(w0, w1, 2u, in.src[2])) {
                return false;
            }
            putf(w1, 26u, 25u, static_cast<uint32_t>(kSpred[in.pred]));
            putf(w1, 24u, 24u, in.sop_mod1);
            putf(w1, 23u, 23u, in.skipinv);
            putf(w1, 22u, 22u, in.nosched);
            putf(w1, 21u, 20u, in.sop_cop);
            putf(w1, 18u, 18u, in.end);
            putf(w1, 15u, 15u, in.sop_mod2);
            putf(w1, 14u, 11u, in.sop_wmask);
            putf(w1, 10u, 9u, in.sop_aop);
            putf(w1, 8u, 6u, in.sop_sel1);
            putf(w1, 5u, 3u, in.sop_sel2);
            putf(w1, 2u, 2u, 0u);
            break;
        }
        case kUsseMov:
            putf(w1, 31u, 27u, 0x05u);
            if (!enc_dst(w0, w1, in.dst) || !enc_rep(w1, in) ||
                !enc_src(w0, w1, 1u, in.src[1])) {
                return false;
            }
            enc_common(w1, in);
            break;

        case kUsseMovc: {
            if (in.movc_type > 4u || in.movc_test > kUsseMovcTpz) return false;
            putf(w1, 31u, 27u, 0x05u);
            putf(w1, 10u, 8u, kMovcDtype[in.movc_type]);
            if (!enc_dst(w0, w1, in.dst) || !enc_rep(w1, in) ||
                !enc_src(w0, w1, 1u, in.src[1]) || !enc_src(w0, w1, 2u, in.src[2])) {
                return false;
            }
            if (!chk_num(in.src[0].bank, in.src[0].num)) return false;
            if (in.src[0].bank != kUsseTemp && in.src[0].bank != kUssePa) return false;
            putf(w0, 20u, 14u, in.src[0].num);
            putf(w1, 2u, 2u, in.src[0].bank == kUssePa ? 1u : 0u);
            putf(w1, 7u, 7u, (in.movc_test == kUsseMovcTnz || in.movc_test == kUsseMovcTpz) ? 1u : 0u);
            putf(w1, 22u, 22u, (in.movc_test == kUsseMovcTn || in.movc_test == kUsseMovcTpz) ? 1u : 0u);
            enc_common(w1, in);
            break;
        }

        case kUssePckU8F32:
        case kUsseUnpckF32U8:
            if (in.op == kUsseUnpckF32U8 && in.bytemask != 0xFu) return false;
            putf(w1, 31u, 27u, 0x08u);
            putf(w1, 8u, 6u, in.op == kUssePckU8F32 ? 0u : 6u);
            putf(w1, 11u, 9u, in.op == kUssePckU8F32 ? 6u : 0u);
            putf(w1, 5u, 2u, in.bytemask);
            putf(w0, 18u, 18u, in.scale);
            if (!enc_dst(w0, w1, in.dst) || !enc_rep(w1, in)) return false;
            if (!chk_num(in.src[1].bank, in.src[1].num) || !chk_num(in.src[2].bank, in.src[2].num)) return false;
            putf(w0, 13u, 7u, in.src[1].num);
            putf(w0, 31u, 30u, kSrcBankCode[in.src[1].bank] & 3u);
            putf(w1, 17u, 17u, kSrcBankCode[in.src[1].bank] >> 2);
            putf(w0, 17u, 16u, in.src[1].comp);
            putf(w0, 6u, 0u, in.src[2].num);
            putf(w0, 29u, 28u, kSrcBankCode[in.src[2].bank] & 3u);
            putf(w1, 16u, 16u, kSrcBankCode[in.src[2].bank] >> 2);
            putf(w0, 15u, 14u, in.src[2].comp);
            putf(w1, 22u, 22u, in.nosched);
            putf(w1, 18u, 18u, in.end);
            putf(w1, 20u, 20u, in.syncstart);
            putf(w1, 23u, 23u, in.skipinv);
            putf(w1, 26u, 24u, in.pred);
            break;

        case kUsseLimm:
            putf(w1, 31u, 27u, 0x1Fu);
            putf(w1, 26u, 24u, 4u);
            putf(w1, 21u, 20u, 2u);
            if (!enc_dst(w0, w1, in.dst)) return false;
            putf(w0, 20u, 0u, in.imm & 0x1FFFFFu);
            putf(w1, 8u, 4u, (in.imm >> 21) & 0x1Fu);
            putf(w1, 17u, 12u, (in.imm >> 26) & 0x3Fu);
            putf(w1, 11u, 9u, in.pred);
            putf(w1, 18u, 18u, in.end);
            putf(w1, 22u, 22u, in.nosched);
            putf(w1, 23u, 23u, in.skipinv);
            break;

        case kUsseEmit:
            putf(w1, 31u, 27u, 0x1Fu);
            putf(w1, 26u, 24u, 3u);
            putf(w1, 21u, 20u, 2u);
            putf(w1, 17u, 16u, 3u);
            putf(w1, 14u, 12u, in.emit_target);
            putf(w1, 18u, 18u, in.end);
            putf(w0, 31u, 31u, 1u);
            putf(w0, 29u, 29u, 1u);
            putf(w0, 21u, 21u, in.emit_freep);
            break;

        case kUsseWdf:
            if (in.smp_drc > 1u) return false;
            putf(w1, 31u, 27u, 0x1Fu);
            putf(w1, 26u, 24u, 1u);
            putf(w1, 21u, 20u, 2u);
            putf(w1, 1u, 0u, in.smp_drc & 3u);
            break;

        case kUsseNop:
            putf(w1, 31u, 27u, 0x1Fu);
            putf(w1, 8u, 6u, 5u);
            putf(w1, 23u, 23u, in.syncstart);
            putf(w1, 18u, 18u, in.end);
            break;

        case kUsseBa:
        case kUsseBr:
            if (in.offset < -2048 || in.offset > 2047) return false;
            putf(w1, 31u, 27u, 0x1Fu);
            putf(w1, 8u, 6u, in.op == kUsseBa ? 0u : 1u);
            putf(w1, 26u, 24u, in.pred);
            putf(w0, 11u, 0u, static_cast<uint32_t>(in.offset) & 0xFFFu);
            break;

        case kUsseTest:
            if (!enc_dst(w0, w1, in.dst) || !enc_src(w0, w1, 1u, in.src[1]) || !enc_src(w0, w1, 2u, in.src[2])) {
                return false;
            }
            if (in.src[1].neg || in.src[1].abs || in.src[2].neg || in.src[2].abs) return false;
            if (in.test_pdst > 3u || (in.mask != 1u && in.test_pdst != 0u)) return false;
            putf(w1, 31u, 27u, 0x09u);
            putf(w1, 26u, 24u, in.pred);
            putf(w1, 23u, 23u, in.skipinv);
            putf(w1, 15u, 12u, in.mask);
            putf(w1, 11u, 7u, in.test_type);
            putf(w1, 6u, 4u, in.test_chan);
            putf(w1, 3u, 2u, in.test_pdst);
            putf(w0, 19u, 14u, in.test_alu);
            putf(w0, 20u, 20u, in.test_wr);
            break;

        case kUsseSmp:
            if (in.syncstart || in.pred || in.repeat || in.mask != 1u || in.smp_drc > 1u) return false;
            if (in.smp_dim < 1u || in.smp_dim > 3u) return false;
            if (in.dst.bank != kUsseTemp && in.dst.bank != kUssePa) return false;
            if (in.src[0].bank >= kUsseBankCount || kSmpS0Code[in.src[0].bank] == 0xFFu) return false;
            if (!chk_num(in.dst.bank, in.dst.num) || !chk_num(in.src[0].bank, in.src[0].num) ||
                !chk_num(in.src[1].bank, in.src[1].num)) {
                return false;
            }
            putf(w1, 31u, 27u, 0x1Cu);
            putf(w1, 11u, 10u, static_cast<uint32_t>(in.smp_dim - 1u));
            putf(w1, 1u, 0u, in.smp_drc & 3u);
            putf(w0, 27u, 21u, in.dst.num);
            putf(w1, 7u, 7u, in.dst.bank == kUssePa ? 1u : 0u);
            putf(w0, 20u, 14u, in.src[0].num);
            putf(w1, 2u, 2u, kSmpS0Code[in.src[0].bank] & 1u);
            putf(w1, 18u, 18u, kSmpS0Code[in.src[0].bank] >> 1);
            putf(w0, 13u, 7u, in.src[1].num);
            putf(w0, 31u, 30u, kSrcBankCode[in.src[1].bank] & 3u);
            putf(w1, 17u, 17u, kSrcBankCode[in.src[1].bank] >> 2);
            if (!enc_rep(w1, in)) return false;
            putf(w1, 23u, 23u, in.skipinv);
            break;

        default:
            return false;
    }

    out = (static_cast<uint64_t>(w1) << 32) | w0;
    return true;
}

bool usse_program_has_end(const uint64_t* code, uint32_t count) {
    if (!code || count == 0u) return false;
    const uint32_t w1 = static_cast<uint32_t>(code[count - 1u] >> 32);
    return (w1 & (1u << 18)) != 0u;
}

// --- Built-in Verified Fast-Path Fragment Programs ---

bool build_frag_color(const BlendDesc& blend, uint32_t blend_const, bool dst_rgba, CompiledFrag& out) {
    (void)dst_rgba;
    out = {};
    out.uses_color = true;
    out.ntemps = (blend.enable || blend.mask != 0xFu) ? 4u : 0u;
    if (!emit_packed_epilogue(out, kUssePa, 0u, blend, blend_const, 0u)) return false;
    return usse_program_has_end(out.code, out.ninsns);
}

bool build_frag_tex_replace(const BlendDesc& blend, uint32_t blend_const, bool dst_rgba, CompiledFrag& out) {
    (void)dst_rgba;
    out = {};
    out.ntex = 1u;
    out.ntemps = (blend.enable || blend.mask != 0xFu) ? 4u : 0u;
    if (!emit_packed_epilogue(out, kUssePa, 1u, blend, blend_const, 0u)) return false;
    return usse_program_has_end(out.code, out.ninsns);
}

bool build_frag_tex_modulate(const BlendDesc& blend, uint32_t blend_const, bool dst_rgba, CompiledFrag& out) {
    (void)dst_rgba;
    out = {};
    out.uses_color = true;
    out.ntex = 1u;
    const bool needs_blend = blend.enable || (blend.mask != 0xFu);
    out.ntemps = needs_blend ? 4u : 0u;
    if (!needs_blend) {
        if (!emit_packed_modulate(out, kUsseOut, 0u, kUssePa, 0u, kUssePa, 1u, true)) return false;
        return usse_program_has_end(out.code, out.ninsns);
    }
    if (!emit_packed_modulate(out, kUsseTemp, 0u, kUssePa, 0u, kUssePa, 1u, false)) return false;
    if (!emit_packed_epilogue(out, kUsseTemp, 0u, blend, blend_const, 1u)) return false;
    return usse_program_has_end(out.code, out.ninsns);
}

bool build_frag_dual_tex_modulate(const BlendDesc& blend, uint32_t blend_const, bool dst_rgba, CompiledFrag& out) {
    (void)dst_rgba;
    out = {};
    out.uses_color = true;
    out.ntex = 2u;
    out.ntemps = 4u;
    const bool needs_blend = blend.enable || (blend.mask != 0xFu);
    if (!emit_packed_modulate(out, kUsseTemp, 0u, kUssePa, 1u, kUssePa, 2u, false)) return false;
    if (!needs_blend) {
        if (!emit_packed_modulate(out, kUsseOut, 0u, kUsseTemp, 0u, kUssePa, 0u, true)) return false;
        return usse_program_has_end(out.code, out.ninsns);
    }
    if (!emit_packed_modulate(out, kUsseTemp, 1u, kUsseTemp, 0u, kUssePa, 0u, false)) return false;
    if (!emit_packed_epilogue(out, kUsseTemp, 1u, blend, blend_const, 2u)) return false;
    return usse_program_has_end(out.code, out.ninsns);
}

// --- Programmable krnl gpu::shader::Module Fragment IR -> SGX535 USSE Compiler ---

bool compile_fragment_ir(const gpu::shader::Module& ir,
                         const BlendDesc& blend, uint32_t blend_const,
                         bool dst_rgba, CompiledFrag& out,
                         uint32_t* fail_reason) {
    namespace S = gpu::shader;
    out = {};
    auto fail = [&](uint32_t code, uint32_t det = 0u) -> bool {
        if (fail_reason) *fail_reason = (code << 16) | (det & 0xFFFFu);
        return false;
    };
    if (ir.stage != S::Stage::kFragment) return fail(1u, static_cast<uint32_t>(ir.stage));
    if (ir.outputs.size() != 1u || ir.outputs[0].sem != S::Sem::kColor || ir.outputs[0].index != 0u) {
        return fail(2u, static_cast<uint32_t>(ir.outputs.size()));
    }
    if (!ir.images.empty() || !ir.sbufs.empty()) return fail(3u);
    if (ir.temps > 22u) return fail(4u, ir.temps);

    // 1. Inspect inputs, copy-propagated texcoords, texture ops, kill/discard, and constant buffers.
    int color_in = -1;
    uint32_t ntex = 0u;
    uint32_t tex_unit[kMaxFragTexUnits]{};
    uint32_t tex_in[kMaxFragTexUnits]{};
    int cb_buf = -1;
    uint32_t max_cb_idx = 0u;
    bool has_kill = false;
    int temp_from_in[24];
    for (uint32_t i = 0; i < 24u; ++i) temp_from_in[i] = -1;

    auto note_src = [&](const S::Src& s) -> bool {
        if (s.rel != S::kNoRel) return false;
        if (s.file == S::File::kConst) {
            if (cb_buf < 0) cb_buf = static_cast<int>(s.buf);
            else if (cb_buf != static_cast<int>(s.buf)) return false;
            if (s.index + 1u > max_cb_idx) max_cb_idx = s.index + 1u;
        }
        return true;
    };

    // Detect `if (cond) { kill; } endif` pattern emitted by GL_ALPHA_TEST / GLSL discard.
    auto is_if_kill = [&](size_t idx, size_t& out_endif) -> bool {
        if (idx + 2u >= ir.code.size()) return false;
        if (ir.code[idx].op != S::Op::kIf) return false;
        size_t j = idx + 1u;
        while (j < ir.code.size() && ir.code[j].op == S::Op::kNop) ++j;
        if (j >= ir.code.size() || ir.code[j].op != S::Op::kKill ||
            ir.code[j].src[0].file != S::File::kNone) {
            return false;
        }
        ++j;
        while (j < ir.code.size() && ir.code[j].op == S::Op::kNop) ++j;
        if (j >= ir.code.size() || ir.code[j].op != S::Op::kEndIf) return false;
        out_endif = j;
        return true;
    };

    for (size_t i = 0; i < ir.code.size(); ++i) {
        const auto& ins = ir.code[i];
        if (ins.dst.rel != S::kNoRel) return fail(5u, static_cast<uint32_t>(ins.op));

        size_t endif_idx = 0u;
        if (is_if_kill(i, endif_idx)) {
            if (!note_src(ins.src[0])) return fail(6u, static_cast<uint32_t>(ins.op));
            has_kill = true;
            i = endif_idx;
            continue;
        }

        // Track simple `mov rT, in[I]` for copy-propagated texcoords.
        if (ins.dst.file == S::File::kTemp && ins.dst.index < 24u) {
            if (ins.op == S::Op::kMov && !ins.dst.sat && ins.src[0].file == S::File::kInput &&
                !ins.src[0].abs && !ins.src[0].neg && ins.src[0].rel == S::kNoRel &&
                S::swz_comp(ins.src[0].swizzle, 0) == 0 && S::swz_comp(ins.src[0].swizzle, 1) == 1 &&
                (ins.dst.mask & 0x3u) == 0x3u) {
                temp_from_in[ins.dst.index] = static_cast<int>(ins.src[0].index);
            } else {
                temp_from_in[ins.dst.index] = -1;
            }
        }

        switch (ins.op) {
            case S::Op::kNop:
            case S::Op::kRet:
            case S::Op::kElse:
            case S::Op::kEndIf:
            case S::Op::kLoop:
            case S::Op::kEndLoop:
            case S::Op::kBreak:
            case S::Op::kCont:
                break;
            case S::Op::kIf:
                if (!note_src(ins.src[0])) return fail(6u, static_cast<uint32_t>(ins.op));
                break;
            case S::Op::kKill:
                if (ins.src[0].file != S::File::kNone && !note_src(ins.src[0])) {
                    return fail(6u, static_cast<uint32_t>(ins.op));
                }
                has_kill = true;
                break;
            case S::Op::kMov:
            case S::Op::kRcp:
            case S::Op::kRsq:
            case S::Op::kSqrt:
            case S::Op::kExp2:
            case S::Op::kLog2:
            case S::Op::kFloor:
            case S::Op::kCeil:
            case S::Op::kFract:
            case S::Op::kSign:
            case S::Op::kDdx:
            case S::Op::kDdy:
            case S::Op::kNot:
                if (!note_src(ins.src[0])) return fail(6u, static_cast<uint32_t>(ins.op));
                break;
            case S::Op::kAdd:
            case S::Op::kMul:
            case S::Op::kDiv:
            case S::Op::kPow:
            case S::Op::kMin:
            case S::Op::kMax:
            case S::Op::kDp2:
            case S::Op::kDp3:
            case S::Op::kDp4:
            case S::Op::kSlt:
            case S::Op::kSle:
            case S::Op::kSge:
            case S::Op::kSgt:
            case S::Op::kSeq:
            case S::Op::kSne:
            case S::Op::kAnd:
            case S::Op::kOr:
            case S::Op::kXor:
                if (!note_src(ins.src[0]) || !note_src(ins.src[1])) return fail(6u, static_cast<uint32_t>(ins.op));
                break;
            case S::Op::kMad:
            case S::Op::kSel:
                if (!note_src(ins.src[0]) || !note_src(ins.src[1]) || !note_src(ins.src[2])) {
                    return fail(6u, static_cast<uint32_t>(ins.op));
                }
                break;
            case S::Op::kTex:
            case S::Op::kTxp: {
                if (ins.target != S::TexTarget::k2D || S::has_tex_offset(ins)) {
                    return fail(7u, static_cast<uint32_t>(ins.target));
                }
                if (ins.src[0].abs || ins.src[0].neg || ins.src[0].rel != S::kNoRel) {
                    return fail(8u, static_cast<uint32_t>(ins.src[0].file));
                }
                if (S::swz_comp(ins.src[0].swizzle, 0) != 0 || S::swz_comp(ins.src[0].swizzle, 1) != 1) {
                    return fail(9u, ins.src[0].swizzle);
                }
                int src_in = -1;
                if (ins.src[0].file == S::File::kInput) {
                    src_in = static_cast<int>(ins.src[0].index);
                } else if (ins.src[0].file == S::File::kTemp && ins.src[0].index < 24u) {
                    src_in = temp_from_in[ins.src[0].index];
                }
                if (src_in < 0) return fail(10u, static_cast<uint32_t>(ins.src[0].file));

                bool found = false;
                for (uint32_t t = 0; t < ntex; ++t) {
                    if (tex_unit[t] == ins.unit) {
                        if (tex_in[t] != static_cast<uint32_t>(src_in)) return fail(11u, ins.unit);
                        found = true;
                        break;
                    }
                }
                if (!found) {
                    if (ntex >= kMaxFragTexUnits) return fail(12u, ntex);
                    tex_unit[ntex] = ins.unit;
                    tex_in[ntex]   = static_cast<uint32_t>(src_in);
                    ++ntex;
                }
                break;
            }
            default:
                return fail(13u, static_cast<uint32_t>(ins.op));
        }
    }

    if (max_cb_idx * 4u > kMaxFragSaDwords) return fail(14u, max_cb_idx);

    // Find a single color input if any non-tex instruction reads a non-texcoord File::kInput.
    auto is_tex_input = [&](uint32_t in_idx) -> bool {
        for (uint32_t t = 0; t < ntex; ++t) {
            if (tex_in[t] == in_idx) return true;
        }
        return false;
    };
    for (size_t i = 0; i < ir.code.size(); ++i) {
        const auto& ins = ir.code[i];
        if (ins.op == S::Op::kTex || ins.op == S::Op::kTxp) continue;
        // Skip pure copy-prop moves of a texcoord input into a temp.
        if (ins.op == S::Op::kMov && ins.src[0].file == S::File::kInput && is_tex_input(ins.src[0].index)) {
            continue;
        }
        for (uint32_t k = 0; k < 3u; ++k) {
            if (ins.src[k].file == S::File::kInput) {
                if (color_in < 0) color_in = static_cast<int>(ins.src[k].index);
                else if (color_in != static_cast<int>(ins.src[k].index)) {
                    return fail(15u, ins.src[k].index);
                }
            }
        }
    }

    // Reject unsupported system-value fragment inputs (kFragCoord, kFrontFace, kPrimitiveId, etc.).
    auto supported_input_sem = [](S::Sem sem) -> bool {
        return sem == S::Sem::kGeneric || sem == S::Sem::kColor ||
               sem == S::Sem::kTexCoord || sem == S::Sem::kFog ||
               sem == S::Sem::kPointCoord;
    };
    for (uint32_t t = 0; t < ntex; ++t) {
        if (tex_in[t] >= ir.inputs.size() || !supported_input_sem(ir.inputs[tex_in[t]].sem)) {
            return fail(15u, 0x100u | tex_in[t]);
        }
    }
    if (color_in >= 0) {
        const uint32_t ci = static_cast<uint32_t>(color_in);
        if (ci >= ir.inputs.size() || !supported_input_sem(ir.inputs[ci].sem)) {
            return fail(15u, 0x200u | ci);
        }
    }

    out.uses_color  = (color_in >= 0);
    out.has_kill    = has_kill;
    out.color_input = (color_in >= 0) ? static_cast<uint32_t>(color_in) : 0u;
    out.ntex        = ntex;
    for (uint32_t t = 0; t < ntex; ++t) {
        out.tex_unit[t]  = tex_unit[t];
        out.tex_input[t] = tex_in[t];
    }
    if (cb_buf >= 0 && max_cb_idx > 0u) {
        out.cb_buf        = static_cast<uint16_t>(cb_buf);
        out.cb_vec4_count = max_cb_idx;
        out.sa_dwords     = max_cb_idx * 4u;
    }

    // 2. Register layout in temporary bank r[]:
    //   r[0..3]                               : color output vec4 (o_col)
    //   r[4..7]                               : unpacked color input (if uses_color)
    //   r[8..8+4*ntex-1]                      : unpacked texel[0..ntex-1]
    //   r[temp_base + 4*t .. +3]              : IR temp t (0..num_temps-1)
    //   r[r_kill]                             : kill flag (0 = alive, !=0 = killed) if has_kill
    //   r[r_scr + 0..13]                      : scratch registers (imm loads, intermediates, blend)
    const uint8_t r_out   = 0u;
    const uint8_t r_cin   = 4u;
    const uint8_t r_tex   = 8u;
    const uint8_t r_temps = static_cast<uint8_t>(r_tex + ntex * 4u);
    const uint8_t r_kill  = static_cast<uint8_t>(r_temps + ir.temps * 4u);
    const uint8_t r_scr   = static_cast<uint8_t>(r_kill + (has_kill ? 1u : 0u));
    if (static_cast<uint32_t>(r_scr) + 14u > 120u) return fail(16u, r_scr);
    out.ntemps = static_cast<uint32_t>(r_scr) + 14u;

    auto emit_ir = [&](UsseInsn in) -> bool {
        if (in.op != kUsseLimm && in.op != kUsseSopwm && in.repeat == 0u && in.mask == 0u) {
            in.mask = 1u;
        }
        in.skipinv = 1u;
        return append_insn(out, in);
    };

    // 3. Prologue: unpack pa0 (packed vertex color) and pa[1+t] (pre-iterated texels) into f32 quads.
    if (out.uses_color) {
        if (!emit_unpack_u8_to_f32(out, r_cin, 0u, false)) return fail(17u, 0u);
    }
    for (uint32_t t = 0; t < ntex; ++t) {
        if (!emit_unpack_u8_to_f32(out, static_cast<uint8_t>(r_tex + t * 4u),
                                   static_cast<uint8_t>(1u + t), false)) {
            return fail(17u, 1u + t);
        }
    }
    if (has_kill) {
        UsseInsn zk{};
        zk.op = kUsseMov;
        zk.dst = reg(kUsseTemp, r_kill);
        zk.src[1] = reg(kUsseConst, kUsseCZero);
        if (!emit_ir(zk)) return fail(17u, 99u);
    }

    // Helper: materialize one scalar component of S::Src into a UsseOperand (may emit LIMM into scr_reg).
    auto load_src_comp = [&](const S::Src& s, uint32_t c, uint8_t scr_reg, UsseOperand& opnd) -> bool {
        const uint8_t sw = S::swz_comp(s.swizzle, c);
        if (s.file == S::File::kTemp) {
            opnd = reg(kUsseTemp, static_cast<uint8_t>(r_temps + s.index * 4u + sw), s.neg ? 1u : 0u, s.abs ? 1u : 0u);
            return true;
        }
        if (s.file == S::File::kInput) {
            opnd = reg(kUsseTemp, static_cast<uint8_t>(r_cin + sw), s.neg ? 1u : 0u, s.abs ? 1u : 0u);
            return true;
        }
        if (s.file == S::File::kOutput) {
            opnd = reg(kUsseTemp, static_cast<uint8_t>(r_out + sw), s.neg ? 1u : 0u, s.abs ? 1u : 0u);
            return true;
        }
        if (s.file == S::File::kConst) {
            opnd = reg(kUsseSa, static_cast<uint8_t>(s.index * 4u + sw), s.neg ? 1u : 0u, s.abs ? 1u : 0u);
            return true;
        }
        if (s.file == S::File::kImm && static_cast<size_t>(s.index) * 4u + sw < ir.imm.size()) {
            const uint32_t raw_bits = ir.imm[static_cast<size_t>(s.index) * 4u + sw];
            float v = 0.0f;
            __builtin_memcpy(&v, &raw_bits, sizeof(v));
            if (s.abs && v < 0.0f) v = -v;
            if (s.neg) v = -v;
            const uint32_t bits = f32_bits(v);
            if (bits == 0x00000000u) {
                opnd = reg(kUsseConst, kUsseCZero);
                return true;
            }
            if (bits == 0x3F800000u) {
                opnd = reg(kUsseConst, kUsseCOne);
                return true;
            }
            UsseInsn li{};
            li.op = kUsseLimm;
            li.dst = reg(kUsseTemp, scr_reg);
            li.imm = bits;
            if (!emit_ir(li)) return false;
            opnd = reg(kUsseTemp, scr_reg);
            return true;
        }
        return false;
    };

    auto dst_reg_base = [&](const S::Dst& d, uint8_t& base) -> bool {
        if (d.file == S::File::kTemp) {
            base = static_cast<uint8_t>(r_temps + d.index * 4u);
            return true;
        }
        if (d.file == S::File::kOutput && d.index == 0u) {
            base = r_out;
            return true;
        }
        return false;
    };

    auto emit_sat_clamp = [&](uint8_t reg_num) -> bool {
        UsseInsn mx{};
        mx.op = kUsseMax;
        mx.dst = reg(kUsseTemp, reg_num);
        mx.src[1] = reg(kUsseTemp, reg_num);
        mx.src[2] = reg(kUsseConst, kUsseCZero);
        if (!emit_ir(mx)) return false;
        UsseInsn mn{};
        mn.op = kUsseMin;
        mn.dst = reg(kUsseTemp, reg_num);
        mn.src[1] = reg(kUsseTemp, reg_num);
        mn.src[2] = reg(kUsseConst, kUsseCOne);
        return emit_ir(mn);
    };

    // Control-flow stacks for structured IF/ELSE/ENDIF and LOOP/BREAK/CONT/ENDLOOP.
    struct IfFrame {
        uint32_t br_false_pc = 0u;
        uint32_t br_end_pc = 0u;
        bool     has_else = false;
    };
    struct LoopFrame {
        uint32_t start_pc = 0u;
        uint32_t break_pcs[8]{};
        uint32_t nbreaks = 0u;
    };
    IfFrame   if_stack[16]{};
    uint32_t  if_sp = 0u;
    LoopFrame loop_stack[8]{};
    uint32_t  loop_sp = 0u;
    uint32_t  ret_pcs[16]{};
    uint32_t  nrets = 0u;
    bool      prev_was_br = false;

    auto emit_br = [&](uint8_t pred, int32_t offset, uint32_t& out_pc) -> bool {
        // SGX535 erratum: never place two branch instructions in the same 2-instruction pair.
        if (prev_was_br && (out.ninsns & 1u) != 0u) {
            UsseInsn nop{};
            nop.op = kUsseNop;
            if (!append_insn(out, nop)) return false;
        }
        out_pc = out.ninsns;
        UsseInsn br{};
        br.op = kUsseBr;
        br.pred = pred;
        br.offset = offset;
        prev_was_br = true;
        return append_insn(out, br);
    };
    auto patch_br = [&](uint32_t br_pc, uint8_t pred, uint32_t target_pc) -> bool {
        const int32_t off = static_cast<int32_t>(target_pc) - static_cast<int32_t>(br_pc);
        UsseInsn br{};
        br.op = kUsseBr;
        br.pred = pred;
        br.offset = off;
        uint64_t w = 0u;
        if (!usse_encode(br, w)) return false;
        out.code[br_pc] = w;
        return true;
    };

    // 4. Lower each IR instruction.
    for (size_t i = 0; i < ir.code.size(); ++i) {
        const auto& ins = ir.code[i];
        if (ins.op == S::Op::kNop) continue;
        if (ins.op == S::Op::kRet) {
            if (if_sp > 0u || loop_sp > 0u) {
                if (nrets >= 16u) return fail(34u, 0xFFu);
                uint32_t rpc = 0u;
                if (!emit_br(0u, 0, rpc)) return fail(34u, 0xFEu);
                ret_pcs[nrets++] = rpc;
            }
            continue;
        }

        // Skip pure copy-prop moves of a texcoord input into a temp (texcoord is pre-iterated by TAG).
        if (ins.op == S::Op::kMov && ins.src[0].file == S::File::kInput && is_tex_input(ins.src[0].index)) {
            continue;
        }

        // Fast-path `if (cond) { kill; } endif` (avoids branch overhead for alpha test / discard).
        size_t endif_idx = 0u;
        const bool if_kill = is_if_kill(i, endif_idx);
        if (if_kill || ins.op == S::Op::kKill) {
            prev_was_br = false;
            if (if_kill) i = endif_idx;
            if (!if_kill && ins.src[0].file == S::File::kNone) {
                UsseInsn li{};
                li.op = kUsseLimm;
                li.dst = reg(kUsseTemp, r_kill);
                li.imm = 0xFFFFFFFFu;
                if (!emit_ir(li)) return fail(18u, 1u);
            } else {
                UsseOperand kc{};
                if (!load_src_comp(ins.src[0], 0u, static_cast<uint8_t>(r_scr + 4u), kc)) return fail(18u, 2u);
                UsseInsn o{};
                o.op = kUsseOr;
                o.dst = reg(kUsseTemp, r_kill);
                o.src[1] = reg(kUsseTemp, r_kill);
                o.src[2] = kc;
                if (!emit_ir(o)) return fail(18u, 3u);
            }
            continue;
        }

        // Structured control flow: IF / ELSE / ENDIF / LOOP / BREAK / CONT / ENDLOOP.
        if (ins.op == S::Op::kIf) {
            if (if_sp >= 16u) return fail(32u, 1u);
            UsseOperand kc{};
            if (!load_src_comp(ins.src[0], 0u, static_cast<uint8_t>(r_scr + 4u), kc)) return fail(32u, 2u);
            // Flatten neg/abs if any (TEST takes no source modifiers).
            if (kc.neg || kc.abs) {
                UsseInsn mv{};
                mv.op = kUsseMov;
                mv.dst = reg(kUsseTemp, static_cast<uint8_t>(r_scr + 4u));
                mv.src[1] = kc;
                if (!emit_ir(mv)) return fail(32u, 3u);
                kc = reg(kUsseTemp, static_cast<uint8_t>(r_scr + 4u));
            }
            // Bitwise AND with itself tests == 0 (skip IF body when condition is 0).
            UsseInsn tst{};
            tst.op = kUsseTest;
            tst.mask = 1u;
            tst.skipinv = 1u;
            tst.test_type = kUsseTestTaz;
            tst.test_alu = kUsseTestAluAnd;
            tst.test_wr = 1u;
            tst.test_pdst = 0u; // p0
            tst.dst = reg(kUsseTemp, static_cast<uint8_t>(r_scr + 5u));
            tst.src[1] = kc;
            tst.src[2] = kc;
            prev_was_br = false;
            if (!append_insn(out, tst)) return fail(32u, 4u);
            uint32_t br_pc = 0u;
            if (!emit_br(1u /* p0 */, 0, br_pc)) return fail(32u, 5u);
            if_stack[if_sp++] = IfFrame{br_pc, 0u, false};
            continue;
        }
        if (ins.op == S::Op::kElse) {
            if (if_sp == 0u || if_stack[if_sp - 1u].has_else) return fail(32u, 6u);
            uint32_t br_end = 0u;
            if (!emit_br(0u, 0, br_end)) return fail(32u, 7u);
            auto& fr = if_stack[if_sp - 1u];
            if (!patch_br(fr.br_false_pc, 1u, out.ninsns)) return fail(32u, 8u);
            fr.br_end_pc = br_end;
            fr.has_else = true;
            continue;
        }
        if (ins.op == S::Op::kEndIf) {
            if (if_sp == 0u) return fail(32u, 9u);
            const auto& fr = if_stack[--if_sp];
            if (fr.has_else) {
                if (!patch_br(fr.br_end_pc, 0u, out.ninsns)) return fail(32u, 10u);
            } else {
                if (!patch_br(fr.br_false_pc, 1u, out.ninsns)) return fail(32u, 11u);
            }
            continue;
        }
        if (ins.op == S::Op::kLoop) {
            if (loop_sp >= 8u) return fail(33u, 1u);
            loop_stack[loop_sp++] = LoopFrame{out.ninsns, {}, 0u};
            continue;
        }
        if (ins.op == S::Op::kBreak) {
            if (loop_sp == 0u || loop_stack[loop_sp - 1u].nbreaks >= 8u) return fail(33u, 2u);
            uint32_t bpc = 0u;
            if (!emit_br(0u, 0, bpc)) return fail(33u, 3u);
            auto& lf = loop_stack[loop_sp - 1u];
            lf.break_pcs[lf.nbreaks++] = bpc;
            continue;
        }
        if (ins.op == S::Op::kCont) {
            if (loop_sp == 0u) return fail(33u, 4u);
            uint32_t cpc = 0u;
            if (!emit_br(0u, 0, cpc)) return fail(33u, 5u);
            if (!patch_br(cpc, 0u, loop_stack[loop_sp - 1u].start_pc)) return fail(33u, 6u);
            continue;
        }
        if (ins.op == S::Op::kEndLoop) {
            if (loop_sp == 0u) return fail(33u, 7u);
            const auto lf = loop_stack[--loop_sp];
            uint32_t bpc = 0u;
            if (!emit_br(0u, 0, bpc)) return fail(33u, 8u);
            if (!patch_br(bpc, 0u, lf.start_pc)) return fail(33u, 9u);
            for (uint32_t b = 0u; b < lf.nbreaks; ++b) {
                if (!patch_br(lf.break_pcs[b], 0u, out.ninsns)) return fail(33u, 10u);
            }
            continue;
        }

        prev_was_br = false;

        uint8_t dbase = 0u;
        if (!dst_reg_base(ins.dst, dbase)) return fail(19u, static_cast<uint32_t>(ins.dst.file));

        if (ins.op == S::Op::kTex || ins.op == S::Op::kTxp) {
            uint32_t slot = 0u;
            for (; slot < ntex; ++slot) {
                if (tex_unit[slot] == ins.unit) break;
            }
            if (slot >= ntex) return fail(20u, ins.unit);
            const uint8_t tbase = static_cast<uint8_t>(r_tex + slot * 4u);
            for (uint32_t c = 0; c < 4u; ++c) {
                if (!((ins.dst.mask >> c) & 1u)) continue;
                UsseInsn mv{};
                mv.op = kUsseMov;
                mv.dst = reg(kUsseTemp, static_cast<uint8_t>(dbase + c));
                mv.src[1] = reg(kUsseTemp, static_cast<uint8_t>(tbase + c));
                if (!emit_ir(mv)) return fail(21u, c);
            }
            continue;
        }

        if (ins.op == S::Op::kDp2 || ins.op == S::Op::kDp3 || ins.op == S::Op::kDp4) {
            const uint32_t ncomp = (ins.op == S::Op::kDp2) ? 2u : (ins.op == S::Op::kDp3 ? 3u : 4u);
            // Compute scalar dot product into r_scr+0 using FMAD chain.
            for (uint32_t c = 0; c < ncomp; ++c) {
                UsseOperand a{}, b{};
                if (!load_src_comp(ins.src[0], c, static_cast<uint8_t>(r_scr + 1u), a)) return false;
                if (!load_src_comp(ins.src[1], c, static_cast<uint8_t>(r_scr + 2u), b)) return false;
                // src0 of MAD must be TEMP or PA
                if (a.bank != kUsseTemp && a.bank != kUssePa) {
                    UsseInsn mv{};
                    mv.op = kUsseMov;
                    mv.dst = reg(kUsseTemp, static_cast<uint8_t>(r_scr + 1u));
                    mv.src[1] = reg(static_cast<UsseBank>(a.bank), a.num);
                    if (!emit_ir(mv)) return false;
                    a.bank = kUsseTemp;
                    a.num = static_cast<uint8_t>(r_scr + 1u);
                }
                UsseInsn m{};
                m.op = kUsseMad;
                m.dst = reg(kUsseTemp, r_scr);
                m.src[0] = a;
                m.src[1] = b;
                m.src[2] = (c == 0u) ? reg(kUsseConst, kUsseCZero) : reg(kUsseTemp, r_scr);
                if (!emit_ir(m)) return false;
            }
            if (ins.dst.sat && !emit_sat_clamp(r_scr)) return false;
            for (uint32_t c = 0; c < 4u; ++c) {
                if (!((ins.dst.mask >> c) & 1u)) continue;
                UsseInsn mv{};
                mv.op = kUsseMov;
                mv.dst = reg(kUsseTemp, static_cast<uint8_t>(dbase + c));
                mv.src[1] = reg(kUsseTemp, r_scr);
                if (!emit_ir(mv)) return false;
            }
            continue;
        }

        // Component-wise ops: compute into r_scr+0..3 first to avoid write-after-read hazards when dst == src.
        for (uint32_t c = 0; c < 4u; ++c) {
            if (!((ins.dst.mask >> c) & 1u)) continue;
            const uint8_t cdst = static_cast<uint8_t>(r_scr + c);
            UsseOperand s0{}, s1{}, s2{};

            auto ensure_s0_temp = [&](UsseOperand& opnd, uint8_t tmp_r) -> bool {
                if (opnd.bank == kUsseTemp || opnd.bank == kUssePa) return true;
                UsseInsn mv{};
                mv.op = kUsseMov;
                mv.dst = reg(kUsseTemp, tmp_r);
                mv.src[1] = reg(static_cast<UsseBank>(opnd.bank), opnd.num);
                if (!emit_ir(mv)) return false;
                opnd.bank = kUsseTemp;
                opnd.num = tmp_r;
                return true;
            };

            switch (ins.op) {
                case S::Op::kMov:
                    if (!load_src_comp(ins.src[0], c, static_cast<uint8_t>(r_scr + 4u), s0)) return false;
                    if (s0.neg || s0.abs) {
                        if (!ensure_s0_temp(s0, static_cast<uint8_t>(r_scr + 4u))) return false;
                        UsseInsn m{};
                        m.op = kUsseMad;
                        m.dst = reg(kUsseTemp, cdst);
                        m.src[0] = s0;
                        m.src[1] = reg(kUsseConst, kUsseCOne);
                        m.src[2] = reg(kUsseConst, kUsseCZero);
                        if (!emit_ir(m)) return false;
                    } else {
                        UsseInsn mv{};
                        mv.op = kUsseMov;
                        mv.dst = reg(kUsseTemp, cdst);
                        mv.src[1] = s0;
                        if (!emit_ir(mv)) return false;
                    }
                    break;

                case S::Op::kAdd:
                    if (!load_src_comp(ins.src[0], c, static_cast<uint8_t>(r_scr + 4u), s0)) return false;
                    if (!load_src_comp(ins.src[1], c, static_cast<uint8_t>(r_scr + 5u), s1)) return false;
                    if (!ensure_s0_temp(s0, static_cast<uint8_t>(r_scr + 4u))) return false;
                    {
                        UsseInsn m{};
                        m.op = kUsseMad;
                        m.dst = reg(kUsseTemp, cdst);
                        m.src[0] = s0;
                        m.src[1] = reg(kUsseConst, kUsseCOne);
                        m.src[2] = s1;
                        if (!emit_ir(m)) return false;
                    }
                    break;

                case S::Op::kMul:
                    if (!load_src_comp(ins.src[0], c, static_cast<uint8_t>(r_scr + 4u), s0)) return false;
                    if (!load_src_comp(ins.src[1], c, static_cast<uint8_t>(r_scr + 5u), s1)) return false;
                    if (!ensure_s0_temp(s0, static_cast<uint8_t>(r_scr + 4u))) return false;
                    {
                        UsseInsn m{};
                        m.op = kUsseMad;
                        m.dst = reg(kUsseTemp, cdst);
                        m.src[0] = s0;
                        m.src[1] = s1;
                        m.src[2] = reg(kUsseConst, kUsseCZero);
                        if (!emit_ir(m)) return false;
                    }
                    break;

                case S::Op::kMad:
                    if (!load_src_comp(ins.src[0], c, static_cast<uint8_t>(r_scr + 4u), s0)) return false;
                    if (!load_src_comp(ins.src[1], c, static_cast<uint8_t>(r_scr + 5u), s1)) return false;
                    if (!load_src_comp(ins.src[2], c, static_cast<uint8_t>(r_scr + 6u), s2)) return false;
                    if (!ensure_s0_temp(s0, static_cast<uint8_t>(r_scr + 4u))) return false;
                    {
                        UsseInsn m{};
                        m.op = kUsseMad;
                        m.dst = reg(kUsseTemp, cdst);
                        m.src[0] = s0;
                        m.src[1] = s1;
                        m.src[2] = s2;
                        if (!emit_ir(m)) return false;
                    }
                    break;

                case S::Op::kMin:
                case S::Op::kMax:
                    if (!load_src_comp(ins.src[0], c, static_cast<uint8_t>(r_scr + 4u), s0)) return false;
                    if (!load_src_comp(ins.src[1], c, static_cast<uint8_t>(r_scr + 5u), s1)) return false;
                    {
                        UsseInsn m{};
                        m.op = (ins.op == S::Op::kMin) ? kUsseMin : kUsseMax;
                        m.dst = reg(kUsseTemp, cdst);
                        m.src[1] = s0;
                        m.src[2] = s1;
                        if (!emit_ir(m)) return false;
                    }
                    break;

                case S::Op::kRcp:
                case S::Op::kRsq:
                case S::Op::kExp2:
                case S::Op::kLog2:
                    if (!load_src_comp(ins.src[0], c, static_cast<uint8_t>(r_scr + 4u), s0)) return false;
                    {
                        UsseInsn m{};
                        m.op = (ins.op == S::Op::kRcp)  ? kUsseRcp :
                               (ins.op == S::Op::kRsq)  ? kUsseRsq :
                               (ins.op == S::Op::kExp2) ? kUsseExp : kUsseLog;
                        m.dst = reg(kUsseTemp, cdst);
                        m.src[1] = s0;
                        if (!emit_ir(m)) return false;
                    }
                    break;

                case S::Op::kSqrt:
                    if (!load_src_comp(ins.src[0], c, static_cast<uint8_t>(r_scr + 4u), s0)) return false;
                    {
                        UsseInsn rs{};
                        rs.op = kUsseRsq;
                        rs.dst = reg(kUsseTemp, static_cast<uint8_t>(r_scr + 5u));
                        rs.src[1] = s0;
                        if (!emit_ir(rs)) return false;
                        UsseInsn rc{};
                        rc.op = kUsseRcp;
                        rc.dst = reg(kUsseTemp, cdst);
                        rc.src[1] = reg(kUsseTemp, static_cast<uint8_t>(r_scr + 5u));
                        if (!emit_ir(rc)) return false;
                    }
                    break;

                case S::Op::kFract:
                    if (!load_src_comp(ins.src[0], c, static_cast<uint8_t>(r_scr + 4u), s0)) return false;
                    {
                        UsseInsn sf{};
                        sf.op = kUsseSubFlr;
                        sf.dst = reg(kUsseTemp, cdst);
                        sf.src[1] = s0;
                        sf.src[2] = s0;
                        if (!emit_ir(sf)) return false;
                    }
                    break;

                case S::Op::kFloor:
                    if (!load_src_comp(ins.src[0], c, static_cast<uint8_t>(r_scr + 4u), s0)) return fail(22u, 1u);
                    {
                        UsseInsn sf{};
                        sf.op = kUsseSubFlr;
                        sf.dst = reg(kUsseTemp, static_cast<uint8_t>(r_scr + 5u));
                        sf.src[1] = s0;
                        sf.src[2] = s0;
                        if (!emit_ir(sf)) return fail(22u, 2u);
                        if (!ensure_s0_temp(s0, static_cast<uint8_t>(r_scr + 4u))) return fail(22u, 3u);
                        UsseInsn sub{};
                        sub.op = kUsseMad;
                        sub.dst = reg(kUsseTemp, cdst);
                        sub.src[0] = s0;
                        sub.src[1] = reg(kUsseConst, kUsseCOne);
                        sub.src[2] = reg(kUsseTemp, static_cast<uint8_t>(r_scr + 5u), 1u, 0u);
                        if (!emit_ir(sub)) return fail(22u, 4u);
                    }
                    break;

                case S::Op::kCeil:
                    if (!load_src_comp(ins.src[0], c, static_cast<uint8_t>(r_scr + 4u), s0)) return fail(22u, 5u);
                    {
                        // ceil(x) = -floor(-x) = x + fract(-x)
                        UsseOperand neg_s0 = s0;
                        neg_s0.neg = neg_s0.neg ? 0u : 1u;
                        UsseInsn sf{};
                        sf.op = kUsseSubFlr;
                        sf.dst = reg(kUsseTemp, static_cast<uint8_t>(r_scr + 5u));
                        sf.src[1] = neg_s0;
                        sf.src[2] = neg_s0;
                        if (!emit_ir(sf)) return fail(22u, 6u);
                        if (!ensure_s0_temp(s0, static_cast<uint8_t>(r_scr + 4u))) return fail(22u, 7u);
                        UsseInsn add{};
                        add.op = kUsseMad;
                        add.dst = reg(kUsseTemp, cdst);
                        add.src[0] = s0;
                        add.src[1] = reg(kUsseConst, kUsseCOne);
                        add.src[2] = reg(kUsseTemp, static_cast<uint8_t>(r_scr + 5u));
                        if (!emit_ir(add)) return fail(22u, 8u);
                    }
                    break;

                case S::Op::kPow:
                    if (!load_src_comp(ins.src[0], c, static_cast<uint8_t>(r_scr + 4u), s0)) return fail(22u, 9u);
                    if (!load_src_comp(ins.src[1], c, static_cast<uint8_t>(r_scr + 5u), s1)) return fail(22u, 10u);
                    {
                        UsseInsn lg{};
                        lg.op = kUsseLog;
                        lg.dst = reg(kUsseTemp, static_cast<uint8_t>(r_scr + 6u));
                        lg.src[1] = s0;
                        if (!emit_ir(lg)) return fail(22u, 11u);
                        UsseInsn ml{};
                        ml.op = kUsseMad;
                        ml.dst = reg(kUsseTemp, static_cast<uint8_t>(r_scr + 6u));
                        ml.src[0] = reg(kUsseTemp, static_cast<uint8_t>(r_scr + 6u));
                        ml.src[1] = s1;
                        ml.src[2] = reg(kUsseConst, kUsseCZero);
                        if (!emit_ir(ml)) return fail(22u, 12u);
                        UsseInsn ex{};
                        ex.op = kUsseExp;
                        ex.dst = reg(kUsseTemp, cdst);
                        ex.src[1] = reg(kUsseTemp, static_cast<uint8_t>(r_scr + 6u));
                        if (!emit_ir(ex)) return fail(22u, 13u);
                    }
                    break;

                case S::Op::kSign:
                    if (!load_src_comp(ins.src[0], c, static_cast<uint8_t>(r_scr + 4u), s0)) return fail(22u, 14u);
                    {
                        if (!ensure_s0_temp(s0, static_cast<uint8_t>(r_scr + 4u))) return fail(22u, 15u);
                        UsseInsn mc1{};
                        mc1.op = kUsseMovc;
                        mc1.movc_type = 0u; // F32
                        mc1.movc_test = kUsseMovcTnz;
                        mc1.dst = reg(kUsseTemp, static_cast<uint8_t>(r_scr + 5u));
                        mc1.src[0] = s0;
                        mc1.src[1] = reg(kUsseConst, kUsseCOne);
                        mc1.src[2] = reg(kUsseConst, kUsseCZero);
                        if (!emit_ir(mc1)) return fail(22u, 16u);
                        UsseInsn neg1{};
                        neg1.op = kUsseLimm;
                        neg1.dst = reg(kUsseTemp, static_cast<uint8_t>(r_scr + 6u));
                        neg1.imm = 0xBF800000u; // -1.0f
                        if (!emit_ir(neg1)) return fail(22u, 17u);
                        UsseInsn mc2{};
                        mc2.op = kUsseMovc;
                        mc2.movc_type = 0u; // F32
                        mc2.movc_test = kUsseMovcTn;
                        mc2.dst = reg(kUsseTemp, cdst);
                        mc2.src[0] = s0;
                        mc2.src[1] = reg(kUsseTemp, static_cast<uint8_t>(r_scr + 6u));
                        mc2.src[2] = reg(kUsseTemp, static_cast<uint8_t>(r_scr + 5u));
                        if (!emit_ir(mc2)) return fail(22u, 18u);
                    }
                    break;

                case S::Op::kDdx:
                case S::Op::kDdy:
                    if (!load_src_comp(ins.src[0], c, static_cast<uint8_t>(r_scr + 4u), s0)) return fail(22u, 19u);
                    if (!ensure_s0_temp(s0, static_cast<uint8_t>(r_scr + 4u))) return fail(22u, 20u);
                    {
                        UsseInsn d{};
                        d.op = (ins.op == S::Op::kDdx) ? kUsseDsx : kUsseDsy;
                        d.dst = reg(kUsseTemp, cdst);
                        d.src[1] = s0;
                        d.src[2] = s0;
                        if (!emit_ir(d)) return fail(22u, 21u);
                    }
                    break;

                case S::Op::kDiv:
                    if (!load_src_comp(ins.src[0], c, static_cast<uint8_t>(r_scr + 4u), s0)) return fail(23u, 1u);
                    if (!load_src_comp(ins.src[1], c, static_cast<uint8_t>(r_scr + 5u), s1)) return fail(23u, 2u);
                    {
                        UsseInsn rc{};
                        rc.op = kUsseRcp;
                        rc.dst = reg(kUsseTemp, static_cast<uint8_t>(r_scr + 6u));
                        rc.src[1] = s1;
                        if (!emit_ir(rc)) return fail(23u, 3u);
                        if (!ensure_s0_temp(s0, static_cast<uint8_t>(r_scr + 4u))) return fail(23u, 4u);
                        UsseInsn m{};
                        m.op = kUsseMad;
                        m.dst = reg(kUsseTemp, cdst);
                        m.src[0] = s0;
                        m.src[1] = reg(kUsseTemp, static_cast<uint8_t>(r_scr + 6u));
                        m.src[2] = reg(kUsseConst, kUsseCZero);
                        if (!emit_ir(m)) return fail(23u, 5u);
                    }
                    break;

                case S::Op::kSlt:
                case S::Op::kSle:
                case S::Op::kSge:
                case S::Op::kSgt:
                case S::Op::kSeq:
                case S::Op::kSne: {
                    if (!load_src_comp(ins.src[0], c, static_cast<uint8_t>(r_scr + 4u), s0)) return fail(24u, 1u);
                    if (!load_src_comp(ins.src[1], c, static_cast<uint8_t>(r_scr + 5u), s1)) return fail(24u, 2u);
                    const bool swap_ab = (ins.op == S::Op::kSgt || ins.op == S::Op::kSle);
                    UsseOperand lhs = swap_ab ? s1 : s0;
                    UsseOperand rhs = swap_ab ? s0 : s1;
                    if (!ensure_s0_temp(lhs, static_cast<uint8_t>(r_scr + 4u))) return fail(24u, 3u);
                    rhs.neg = rhs.neg ? 0u : 1u;
                    UsseInsn diff{};
                    diff.op = kUsseMad;
                    diff.dst = reg(kUsseTemp, static_cast<uint8_t>(r_scr + 6u));
                    diff.src[0] = lhs;
                    diff.src[1] = reg(kUsseConst, kUsseCOne);
                    diff.src[2] = rhs;
                    if (!emit_ir(diff)) return fail(24u, 4u);

                    UsseInsn all1{};
                    all1.op = kUsseLimm;
                    all1.dst = reg(kUsseTemp, static_cast<uint8_t>(r_scr + 7u));
                    all1.imm = 0xFFFFFFFFu;
                    if (!emit_ir(all1)) return fail(24u, 5u);

                    UsseInsn mc{};
                    mc.op = kUsseMovc;
                    mc.movc_type = 0u; // F32
                    mc.movc_test = (ins.op == S::Op::kSlt || ins.op == S::Op::kSgt) ? kUsseMovcTn :
                                   (ins.op == S::Op::kSge || ins.op == S::Op::kSle) ? kUsseMovcTpz :
                                   (ins.op == S::Op::kSeq) ? kUsseMovcTz : kUsseMovcTnz;
                    mc.dst = reg(kUsseTemp, cdst);
                    mc.src[0] = reg(kUsseTemp, static_cast<uint8_t>(r_scr + 6u));
                    mc.src[1] = reg(kUsseTemp, static_cast<uint8_t>(r_scr + 7u));
                    mc.src[2] = reg(kUsseConst, kUsseCZero);
                    if (!emit_ir(mc)) return fail(24u, 6u);
                    break;
                }

                case S::Op::kSel: {
                    if (!load_src_comp(ins.src[0], c, static_cast<uint8_t>(r_scr + 4u), s0)) return fail(25u, 1u);
                    if (!load_src_comp(ins.src[1], c, static_cast<uint8_t>(r_scr + 5u), s1)) return fail(25u, 2u);
                    if (!load_src_comp(ins.src[2], c, static_cast<uint8_t>(r_scr + 6u), s2)) return fail(25u, 3u);
                    if (!ensure_s0_temp(s0, static_cast<uint8_t>(r_scr + 4u))) return fail(25u, 4u);
                    if (s1.neg || s1.abs) {
                        if (!ensure_s0_temp(s1, static_cast<uint8_t>(r_scr + 5u))) return fail(25u, 5u);
                        UsseInsn m{};
                        m.op = kUsseMad;
                        m.dst = reg(kUsseTemp, static_cast<uint8_t>(r_scr + 5u));
                        m.src[0] = s1;
                        m.src[1] = reg(kUsseConst, kUsseCOne);
                        m.src[2] = reg(kUsseConst, kUsseCZero);
                        if (!emit_ir(m)) return fail(25u, 6u);
                        s1 = reg(kUsseTemp, static_cast<uint8_t>(r_scr + 5u));
                    }
                    if (s2.neg || s2.abs) {
                        if (!ensure_s0_temp(s2, static_cast<uint8_t>(r_scr + 6u))) return fail(25u, 7u);
                        UsseInsn m{};
                        m.op = kUsseMad;
                        m.dst = reg(kUsseTemp, static_cast<uint8_t>(r_scr + 6u));
                        m.src[0] = s2;
                        m.src[1] = reg(kUsseConst, kUsseCOne);
                        m.src[2] = reg(kUsseConst, kUsseCZero);
                        if (!emit_ir(m)) return fail(25u, 8u);
                        s2 = reg(kUsseTemp, static_cast<uint8_t>(r_scr + 6u));
                    }
                    UsseInsn mc{};
                    mc.op = kUsseMovc;
                    mc.movc_type = 3u; // I32
                    mc.movc_test = kUsseMovcTnz;
                    mc.dst = reg(kUsseTemp, cdst);
                    mc.src[0] = s0;
                    mc.src[1] = s1;
                    mc.src[2] = s2;
                    if (!emit_ir(mc)) return fail(25u, 9u);
                    break;
                }

                case S::Op::kNot: {
                    if (!load_src_comp(ins.src[0], c, static_cast<uint8_t>(r_scr + 4u), s0)) return fail(26u, 1u);
                    UsseInsn all1{};
                    all1.op = kUsseLimm;
                    all1.dst = reg(kUsseTemp, static_cast<uint8_t>(r_scr + 5u));
                    all1.imm = 0xFFFFFFFFu;
                    if (!emit_ir(all1)) return fail(26u, 2u);
                    UsseInsn x{};
                    x.op = kUsseXor;
                    x.dst = reg(kUsseTemp, cdst);
                    x.src[1] = s0;
                    x.src[2] = reg(kUsseTemp, static_cast<uint8_t>(r_scr + 5u));
                    if (!emit_ir(x)) return fail(26u, 3u);
                    break;
                }

                case S::Op::kAnd:
                case S::Op::kOr:
                case S::Op::kXor: {
                    if (!load_src_comp(ins.src[0], c, static_cast<uint8_t>(r_scr + 4u), s0)) return fail(27u, 1u);
                    if (!load_src_comp(ins.src[1], c, static_cast<uint8_t>(r_scr + 5u), s1)) return fail(27u, 2u);
                    UsseInsn bw{};
                    bw.op = (ins.op == S::Op::kAnd) ? kUsseAnd :
                            (ins.op == S::Op::kOr)  ? kUsseOr : kUsseXor;
                    bw.dst = reg(kUsseTemp, cdst);
                    bw.src[1] = s0;
                    bw.src[2] = s1;
                    if (!emit_ir(bw)) return fail(27u, 3u);
                    break;
                }

                default:
                    return fail(28u, static_cast<uint32_t>(ins.op));
            }
            if (ins.dst.sat && !emit_sat_clamp(cdst)) return fail(29u, c);
        }

        // Write back scratch results to destination channels.
        for (uint32_t c = 0; c < 4u; ++c) {
            if (!((ins.dst.mask >> c) & 1u)) continue;
            UsseInsn mv{};
            mv.op = kUsseMov;
            mv.dst = reg(kUsseTemp, static_cast<uint8_t>(dbase + c));
            mv.src[1] = reg(kUsseTemp, static_cast<uint8_t>(r_scr + c));
            if (!emit_ir(mv)) return fail(30u, c);
        }
    }

    if (if_sp != 0u || loop_sp != 0u) return fail(34u, if_sp | (loop_sp << 8));

    // Patch any early returns to jump straight to the epilogue.
    for (uint32_t r = 0u; r < nrets; ++r) {
        if (!patch_br(ret_pcs[r], 0u, out.ninsns)) return fail(34u, 0xFDu);
    }

    // 5. Epilogue: pack r_out[0..3] into r_scr, then move or blend into o0 (preserving o0 if killed).
    if (!emit_pack_f32_to_u8(out, kUsseTemp, r_scr, r_out, dst_rgba, false)) return fail(31u, 1u);
    if (!has_kill) {
        if (!emit_packed_epilogue(out, kUsseTemp, r_scr, blend, blend_const, static_cast<uint8_t>(r_scr + 1u))) {
            return fail(31u, 2u);
        }
    } else if (!blend.enable && blend.mask == 0xFu) {
        UsseInsn mc{};
        mc.op = kUsseMovc;
        mc.movc_type = 3u; // I32
        mc.movc_test = kUsseMovcTnz;
        mc.dst = reg(kUsseOut, 0u);
        mc.src[0] = reg(kUsseTemp, r_kill);
        mc.src[1] = reg(kUsseOut, 0u);
        mc.src[2] = reg(kUsseTemp, r_scr);
        mc.mask = 1u;
        mc.skipinv = 1u;
        mc.end = 1u;
        if (!append_insn(out, mc)) return fail(31u, 3u);
    } else {
        const uint8_t r_orig = static_cast<uint8_t>(r_scr + 1u);
        UsseInsn sv{};
        sv.op = kUsseMov;
        sv.dst = reg(kUsseTemp, r_orig);
        sv.src[1] = reg(kUsseOut, 0u);
        if (!emit_ir(sv)) return fail(31u, 4u);
        if (!emit_packed_epilogue(out, kUsseTemp, r_scr, blend, blend_const, static_cast<uint8_t>(r_scr + 2u))) {
            return fail(31u, 5u);
        }
        // Clear .end from the blend's last instruction so the kill select terminates the shader.
        if (out.ninsns == 0u) return fail(31u, 6u);
        out.code[out.ninsns - 1u] &= ~(uint64_t{1} << (32u + 18u));
        UsseInsn mc{};
        mc.op = kUsseMovc;
        mc.movc_type = 3u; // I32
        mc.movc_test = kUsseMovcTnz;
        mc.dst = reg(kUsseOut, 0u);
        mc.src[0] = reg(kUsseTemp, r_kill);
        mc.src[1] = reg(kUsseTemp, r_orig);
        mc.src[2] = reg(kUsseOut, 0u);
        mc.mask = 1u;
        mc.skipinv = 1u;
        mc.end = 1u;
        if (!append_insn(out, mc)) return fail(31u, 7u);
    }
    return usse_program_has_end(out.code, out.ninsns);
}

} // namespace pvr::sgx
