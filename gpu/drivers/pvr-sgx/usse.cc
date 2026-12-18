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
                         bool dst_rgba, CompiledFrag& out) {
    namespace S = gpu::shader;
    out = {};
    if (ir.stage != S::Stage::kFragment) return false;
    if (ir.outputs.size() != 1u || ir.outputs[0].sem != S::Sem::kColor || ir.outputs[0].index != 0u) return false;
    if (!ir.images.empty() || !ir.sbufs.empty()) return false;
    if (ir.temps > 16u) return false;

    // 1. Inspect inputs and texture ops to discover color input, 2D samplers, and constant buffer usage.
    int color_in = -1;
    uint32_t ntex = 0u;
    uint32_t tex_unit[kMaxFragTexUnits]{};
    uint32_t tex_in[kMaxFragTexUnits]{};
    int cb_buf = -1;
    uint32_t max_cb_idx = 0u;

    auto note_src = [&](const S::Src& s) -> bool {
        if (s.rel != S::kNoRel) return false;
        if (s.file == S::File::kConst) {
            if (cb_buf < 0) cb_buf = static_cast<int>(s.buf);
            else if (cb_buf != static_cast<int>(s.buf)) return false;
            if (s.index + 1u > max_cb_idx) max_cb_idx = s.index + 1u;
        }
        return true;
    };

    for (size_t i = 0; i < ir.code.size(); ++i) {
        const auto& ins = ir.code[i];
        if (ins.dst.rel != S::kNoRel) return false;
        switch (ins.op) {
            case S::Op::kNop:
            case S::Op::kRet:
                break;
            case S::Op::kMov:
            case S::Op::kRcp:
            case S::Op::kRsq:
            case S::Op::kSqrt:
            case S::Op::kExp2:
            case S::Op::kLog2:
            case S::Op::kFloor:
            case S::Op::kFract:
                if (!note_src(ins.src[0])) return false;
                break;
            case S::Op::kAdd:
            case S::Op::kMul:
            case S::Op::kMin:
            case S::Op::kMax:
            case S::Op::kDp2:
            case S::Op::kDp3:
            case S::Op::kDp4:
                if (!note_src(ins.src[0]) || !note_src(ins.src[1])) return false;
                break;
            case S::Op::kMad:
                if (!note_src(ins.src[0]) || !note_src(ins.src[1]) || !note_src(ins.src[2])) return false;
                break;
            case S::Op::kTex: {
                if (ins.target != S::TexTarget::k2D || S::has_tex_offset(ins)) return false;
                if (ins.src[0].file != S::File::kInput || ins.src[0].abs || ins.src[0].neg || ins.src[0].rel != S::kNoRel) {
                    return false;
                }
                if (S::swz_comp(ins.src[0].swizzle, 0) != 0 || S::swz_comp(ins.src[0].swizzle, 1) != 1) {
                    return false;
                }
                // Check if this (unit, input) pair is already recorded
                bool found = false;
                for (uint32_t t = 0; t < ntex; ++t) {
                    if (tex_unit[t] == ins.unit) {
                        if (tex_in[t] != ins.src[0].index) return false;
                        found = true;
                        break;
                    }
                }
                if (!found) {
                    if (ntex >= kMaxFragTexUnits) return false;
                    tex_unit[ntex] = ins.unit;
                    tex_in[ntex]   = ins.src[0].index;
                    ++ntex;
                }
                break;
            }
            default:
                return false;
        }
    }

    if (max_cb_idx * 4u > kMaxFragSaDwords) return false;

    // Find a single color input if any non-tex instruction reads File::kInput.
    for (size_t i = 0; i < ir.code.size(); ++i) {
        const auto& ins = ir.code[i];
        if (ins.op == S::Op::kTex) continue;
        for (uint32_t k = 0; k < 3u; ++k) {
            if (ins.src[k].file == S::File::kInput) {
                if (color_in < 0) color_in = static_cast<int>(ins.src[k].index);
                else if (color_in != static_cast<int>(ins.src[k].index)) return false;
            }
        }
    }

    out.uses_color  = (color_in >= 0);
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
    //   r[scratch_base + 0..11]               : scratch registers (imm loads, intermediates, blend)
    const uint8_t r_out   = 0u;
    const uint8_t r_cin   = 4u;
    const uint8_t r_tex   = 8u;
    const uint8_t r_temps = static_cast<uint8_t>(r_tex + ntex * 4u);
    const uint8_t r_scr   = static_cast<uint8_t>(r_temps + ir.temps * 4u);
    if (static_cast<uint32_t>(r_scr) + 16u > 120u) return false;
    out.ntemps = static_cast<uint32_t>(r_scr) + 16u;

    // 3. Prologue: unpack pa0 (packed vertex color) and pa[1+t] (pre-iterated texels) into f32 quads.
    // Note: packed vertex color in pa0 is in target byte order (BGRA if !dst_rgba, RGBA if dst_rgba).
    // Pre-iterated texels in pa[1+t] arrive in BGRA byte order from TAG for kFmt8888.
    if (out.uses_color) {
        if (!emit_unpack_u8_to_f32(out, r_cin, 0u, false)) return false;
    }
    for (uint32_t t = 0; t < ntex; ++t) {
        if (!emit_unpack_u8_to_f32(out, static_cast<uint8_t>(r_tex + t * 4u),
                                   static_cast<uint8_t>(1u + t), false)) {
            return false;
        }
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
            li.skipinv = 1u;
            if (!append_insn(out, li)) return false;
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
        if (!append_insn(out, mx)) return false;
        UsseInsn mn{};
        mn.op = kUsseMin;
        mn.dst = reg(kUsseTemp, reg_num);
        mn.src[1] = reg(kUsseTemp, reg_num);
        mn.src[2] = reg(kUsseConst, kUsseCOne);
        return append_insn(out, mn);
    };

    // 4. Lower each IR instruction.
    for (size_t i = 0; i < ir.code.size(); ++i) {
        const auto& ins = ir.code[i];
        if (ins.op == S::Op::kNop || ins.op == S::Op::kRet) continue;

        uint8_t dbase = 0u;
        if (!dst_reg_base(ins.dst, dbase)) return false;

        if (ins.op == S::Op::kTex) {
            uint32_t slot = 0u;
            for (; slot < ntex; ++slot) {
                if (tex_unit[slot] == ins.unit) break;
            }
            if (slot >= ntex) return false;
            const uint8_t tbase = static_cast<uint8_t>(r_tex + slot * 4u);
            for (uint32_t c = 0; c < 4u; ++c) {
                if (!((ins.dst.mask >> c) & 1u)) continue;
                UsseInsn mv{};
                mv.op = kUsseMov;
                mv.dst = reg(kUsseTemp, static_cast<uint8_t>(dbase + c));
                mv.src[1] = reg(kUsseTemp, static_cast<uint8_t>(tbase + c));
                if (!append_insn(out, mv)) return false;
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
                    if (!append_insn(out, mv)) return false;
                    a.bank = kUsseTemp;
                    a.num = static_cast<uint8_t>(r_scr + 1u);
                }
                UsseInsn m{};
                m.op = kUsseMad;
                m.dst = reg(kUsseTemp, r_scr);
                m.src[0] = a;
                m.src[1] = b;
                m.src[2] = (c == 0u) ? reg(kUsseConst, kUsseCZero) : reg(kUsseTemp, r_scr);
                if (!append_insn(out, m)) return false;
            }
            if (ins.dst.sat && !emit_sat_clamp(r_scr)) return false;
            for (uint32_t c = 0; c < 4u; ++c) {
                if (!((ins.dst.mask >> c) & 1u)) continue;
                UsseInsn mv{};
                mv.op = kUsseMov;
                mv.dst = reg(kUsseTemp, static_cast<uint8_t>(dbase + c));
                mv.src[1] = reg(kUsseTemp, r_scr);
                if (!append_insn(out, mv)) return false;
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
                if (!append_insn(out, mv)) return false;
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
                        if (!append_insn(out, m)) return false;
                    } else {
                        UsseInsn mv{};
                        mv.op = kUsseMov;
                        mv.dst = reg(kUsseTemp, cdst);
                        mv.src[1] = s0;
                        if (!append_insn(out, mv)) return false;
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
                        if (!append_insn(out, m)) return false;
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
                        if (!append_insn(out, m)) return false;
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
                        if (!append_insn(out, m)) return false;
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
                        if (!append_insn(out, m)) return false;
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
                        if (!append_insn(out, m)) return false;
                    }
                    break;

                case S::Op::kSqrt:
                    if (!load_src_comp(ins.src[0], c, static_cast<uint8_t>(r_scr + 4u), s0)) return false;
                    {
                        UsseInsn rs{};
                        rs.op = kUsseRsq;
                        rs.dst = reg(kUsseTemp, static_cast<uint8_t>(r_scr + 5u));
                        rs.src[1] = s0;
                        if (!append_insn(out, rs)) return false;
                        UsseInsn rc{};
                        rc.op = kUsseRcp;
                        rc.dst = reg(kUsseTemp, cdst);
                        rc.src[1] = reg(kUsseTemp, static_cast<uint8_t>(r_scr + 5u));
                        if (!append_insn(out, rc)) return false;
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
                        if (!append_insn(out, sf)) return false;
                    }
                    break;

                case S::Op::kFloor:
                    if (!load_src_comp(ins.src[0], c, static_cast<uint8_t>(r_scr + 4u), s0)) return false;
                    {
                        UsseInsn sf{};
                        sf.op = kUsseSubFlr;
                        sf.dst = reg(kUsseTemp, static_cast<uint8_t>(r_scr + 5u));
                        sf.src[1] = s0;
                        sf.src[2] = s0;
                        if (!append_insn(out, sf)) return false;
                        if (!ensure_s0_temp(s0, static_cast<uint8_t>(r_scr + 4u))) return false;
                        UsseInsn sub{};
                        sub.op = kUsseMad;
                        sub.dst = reg(kUsseTemp, cdst);
                        sub.src[0] = s0;
                        sub.src[1] = reg(kUsseConst, kUsseCOne);
                        sub.src[2] = reg(kUsseTemp, static_cast<uint8_t>(r_scr + 5u), 1u, 0u);
                        if (!append_insn(out, sub)) return false;
                    }
                    break;

                default:
                    return false;
            }
            if (ins.dst.sat && !emit_sat_clamp(cdst)) return false;
        }

        // Write back scratch results to destination channels.
        for (uint32_t c = 0; c < 4u; ++c) {
            if (!((ins.dst.mask >> c) & 1u)) continue;
            UsseInsn mv{};
            mv.op = kUsseMov;
            mv.dst = reg(kUsseTemp, static_cast<uint8_t>(dbase + c));
            mv.src[1] = reg(kUsseTemp, static_cast<uint8_t>(r_scr + c));
            if (!append_insn(out, mv)) return false;
        }
    }

    // 5. Epilogue: pack r_out[0..3] to 8888 and apply hardware blend (or write o0 directly).
    const bool needs_blend = blend.enable || (blend.mask != 0xFu);
    if (!needs_blend) {
        if (!emit_pack_f32_to_u8(out, kUsseOut, 0u, r_out, dst_rgba, true)) return false;
        return usse_program_has_end(out.code, out.ninsns);
    }
    if (!emit_pack_f32_to_u8(out, kUsseTemp, r_scr, r_out, dst_rgba, false)) return false;
    if (!emit_packed_epilogue(out, kUsseTemp, r_scr, blend, blend_const, static_cast<uint8_t>(r_scr + 1u))) {
        return false;
    }
    return usse_program_has_end(out.code, out.ninsns);
}

} // namespace pvr::sgx
