// PowerVR SGX535 USSE Instruction Encoder & Fragment Shader Compiler
// Ported 1:1 from usse_isa.c and usse_cg.c of the open-source SGX535 driver.
// Completely bus-, display-, and OS-agnostic (freestanding C++20).
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/pvr-sgx/usse.h"
#include "drivers/pvr-sgx/usse_internal.h"

namespace pvr::sgx {
namespace {

using detail::reg;
using detail::f32_bits;
using detail::append_insn;
using detail::append_raw;
using detail::emit_packed_epilogue;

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
    out.ntemps = (out.ntemps + 3u) & ~3u;
    if (out.ntemps < 4u) out.ntemps = 4u;
    return usse_program_has_end(out.code, out.ninsns);
}

bool build_frag_tex_replace(const BlendDesc& blend, uint32_t blend_const, bool dst_rgba, CompiledFrag& out) {
    (void)dst_rgba;
    out = {};
    out.ntex = 1u;
    out.ntemps = (blend.enable || blend.mask != 0xFu) ? 4u : 0u;
    if (!emit_packed_epilogue(out, kUssePa, 1u, blend, blend_const, 0u)) return false;
    out.ntemps = (out.ntemps + 3u) & ~3u;
    if (out.ntemps < 4u) out.ntemps = 4u;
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
        out.ntemps = (out.ntemps + 3u) & ~3u;
    if (out.ntemps < 4u) out.ntemps = 4u;
    return usse_program_has_end(out.code, out.ninsns);
    }
    if (!emit_packed_modulate(out, kUsseTemp, 0u, kUssePa, 0u, kUssePa, 1u, false)) return false;
    if (!emit_packed_epilogue(out, kUsseTemp, 0u, blend, blend_const, 1u)) return false;
    out.ntemps = (out.ntemps + 3u) & ~3u;
    if (out.ntemps < 4u) out.ntemps = 4u;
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
        out.ntemps = (out.ntemps + 3u) & ~3u;
    if (out.ntemps < 4u) out.ntemps = 4u;
    return usse_program_has_end(out.code, out.ninsns);
    }
    if (!emit_packed_modulate(out, kUsseTemp, 1u, kUsseTemp, 0u, kUssePa, 0u, false)) return false;
    if (!emit_packed_epilogue(out, kUsseTemp, 1u, blend, blend_const, 2u)) return false;
    out.ntemps = (out.ntemps + 3u) & ~3u;
    if (out.ntemps < 4u) out.ntemps = 4u;
    return usse_program_has_end(out.code, out.ninsns);
}

// --- SGX535 Hardware Vertex Shader Compiler (HW T&L) ---
// Compiles krnl gpu::shader::Module vertex shaders to SGX535 USSE machine code.
// Uniforms are materialized as LIMM immediates patched per draw into a per-pass USSE copy.
bool compile_vertex_ir(const gpu::shader::Module& vs,
                       const gpu::shader::Module& fs,
                       const CompiledFrag& cf,
                       CompiledVert& out,
                       uint32_t* fail_reason) {
    namespace S = gpu::shader;
    auto vfail = [&](uint32_t step, uint32_t detail = 0u) -> bool {
        if (fail_reason) *fail_reason = (step << 16) | (detail & 0xFFFFu);
        return false;
    };
    out = {};
    if (vs.stage != S::Stage::kVertex || vs.code.empty()) return vfail(1u);
    if (vs.inputs.size() > 32u || vs.outputs.size() > 32u || vs.temps > 32u) return vfail(2u, vs.temps);

    // 1. Resolve VS outputs consumed by the fragment shader + clip-space position.
    int32_t pos_out = -1;
    int32_t col_out = -1;
    int32_t tex_out[kMaxFragTexUnits];
    for (uint32_t t = 0u; t < kMaxFragTexUnits; ++t) tex_out[t] = -1;

    auto find_vs_out = [&](S::Sem sem, uint8_t idx) -> int32_t {
        for (size_t i = 0; i < vs.outputs.size(); ++i) {
            if (vs.outputs[i].sem == sem && vs.outputs[i].index == idx) return static_cast<int32_t>(i);
        }
        return -1;
    };

    pos_out = find_vs_out(S::Sem::kPosition, 0u);
    if (pos_out < 0) return false;

    if (cf.uses_color) {
        if (cf.color_input >= fs.inputs.size()) return false;
        const auto& fi = fs.inputs[cf.color_input];
        if (fi.sem == S::Sem::kPointCoord || fi.sem == S::Sem::kPosition) return false;
        col_out = find_vs_out(fi.sem, fi.index);
        if (col_out < 0) return false;
    }
    for (uint32_t t = 0u; t < cf.ntex; ++t) {
        if (cf.tex_input[t] >= fs.inputs.size()) return false;
        const auto& fi = fs.inputs[cf.tex_input[t]];
        if (fi.sem == S::Sem::kPointCoord || fi.sem == S::Sem::kPosition) return false;
        tex_out[t] = find_vs_out(fi.sem, fi.index);
        if (tex_out[t] < 0) return false;
    }

    // 2. Scan IR: reject unsupported constructs, find used inputs/components and dense temp map.
    uint8_t in_mask[32]{};
    bool temp_used[32]{};
    for (const auto& ins : vs.code) {
        if (ins.dst.rel != S::kNoRel) return false;
        if (ins.dst.file == S::File::kTemp) {
            if (ins.dst.index >= 32u) return false;
            temp_used[ins.dst.index] = true;
        }
        const uint8_t nsrcs = S::op_info(ins.op).srcs;
        const bool is_dp = (ins.op == S::Op::kDp2 || ins.op == S::Op::kDp3 || ins.op == S::Op::kDp4);
        const uint32_t dp_n = (ins.op == S::Op::kDp2) ? 2u : (ins.op == S::Op::kDp3 ? 3u : 4u);
        for (uint8_t s = 0u; s < nsrcs; ++s) {
            const auto& src = ins.src[s];
            if (src.rel != S::kNoRel) return false;
            if (src.file == S::File::kTemp) {
                if (src.index >= 32u) return false;
                temp_used[src.index] = true;
            } else if (src.file == S::File::kInput) {
                if (src.index >= vs.inputs.size()) return false;
                if (is_dp) {
                    for (uint32_t c = 0u; c < dp_n; ++c) in_mask[src.index] |= static_cast<uint8_t>(1u << S::swz_comp(src.swizzle, c));
                } else if (ins.op == S::Op::kIf) {
                    in_mask[src.index] |= static_cast<uint8_t>(1u << S::swz_comp(src.swizzle, 0u));
                } else {
                    for (uint32_t c = 0u; c < 4u; ++c) {
                        if ((ins.dst.mask >> c) & 1u) {
                            in_mask[src.index] |= static_cast<uint8_t>(1u << S::swz_comp(src.swizzle, c));
                        }
                    }
                }
            }
        }
    }

    // Pack used VS inputs into pa[0..vtx_in_floats-1] (PA bank limit = 32 dwords).
    uint8_t in_pa_base[32]{};
    uint32_t pa_cur = 0u;
    for (size_t i = 0; i < vs.inputs.size(); ++i) {
        if (!in_mask[i]) continue;
        // System-value vertex inputs (e.g. kVertexId, kInstanceId) are not streamed in VBs.
        if (vs.inputs[i].sem == S::Sem::kVertexId || vs.inputs[i].sem == S::Sem::kInstanceId) return false;
        if (out.ninputs >= kMaxVertInputs) return false;
        uint8_t ncomp = 0u;
        for (uint8_t c = 0u; c < 4u; ++c) {
            if (in_mask[i] & (1u << c)) ncomp = static_cast<uint8_t>(c + 1u);
        }
        in_pa_base[i] = static_cast<uint8_t>(pa_cur);
        out.in_idx[out.ninputs]    = static_cast<uint8_t>(i);
        out.in_pa_off[out.ninputs] = static_cast<uint8_t>(pa_cur);
        out.in_ncomp[out.ninputs]  = ncomp;
        ++out.ninputs;
        pa_cur += ncomp;
    }
    if (pa_cur == 0u) pa_cur = 4u; // Always fetch at least 4 floats so DOUTD is non-empty
    const uint32_t vtx_in_rec = record_floats(pa_cur);
    if (!vtx_in_rec || vtx_in_rec > 32u) return false;
    out.vtx_in_floats  = vtx_in_rec;
    out.vtx_out_floats = record_floats(8u + 3u * (cf.ntex ? cf.ntex : 1u));
    if (!out.vtx_out_floats || out.vtx_out_floats > 48u) return false;

    // Compute liveness intervals [first_def, last_use] for File::kTemp and greedily pack into
    // minimal physical vec4 temp slots (dramatically cuts vtx_ntemps for higher SGX535 USSE occupancy!).
    uint32_t first_def[32];
    uint32_t last_use[32];
    for (uint32_t t = 0u; t < 32u; ++t) { first_def[t] = 0xFFFFFFFFu; last_use[t] = 0u; }
    uint32_t loop_depth = 0u;
    uint32_t loop_start[8]{};
    for (uint32_t pc = 0u; pc < static_cast<uint32_t>(vs.code.size()); ++pc) {
        const auto& ins = vs.code[pc];
        if (ins.op == S::Op::kLoop && loop_depth < 8u) {
            loop_start[loop_depth++] = pc;
        } else if (ins.op == S::Op::kEndLoop && loop_depth > 0u) {
            const uint32_t ls = loop_start[--loop_depth];
            for (uint32_t t = 0u; t < 32u; ++t) {
                if (temp_used[t] && first_def[t] <= pc && last_use[t] >= ls) last_use[t] = pc;
            }
        }
        if (ins.dst.file == S::File::kTemp && ins.dst.index < 32u) {
            if (pc < first_def[ins.dst.index]) first_def[ins.dst.index] = pc;
            if (pc > last_use[ins.dst.index])  last_use[ins.dst.index]  = pc;
        }
        const uint8_t ns = S::op_info(ins.op).srcs;
        for (uint8_t s = 0u; s < ns; ++s) {
            if (ins.src[s].file == S::File::kTemp && ins.src[s].index < 32u) {
                if (pc < first_def[ins.src[s].index]) first_def[ins.src[s].index] = pc;
                if (pc > last_use[ins.src[s].index])  last_use[ins.src[s].index]  = pc;
            }
        }
    }
    uint8_t temp_slot[32]{};
    uint32_t slot_end[32]{};
    uint32_t used_temps = 0u;
    for (uint32_t t = 0u; t < 32u; ++t) {
        if (!temp_used[t]) continue;
        uint32_t chosen = used_temps;
        for (uint32_t s = 0u; s < used_temps; ++s) {
            if (slot_end[s] < first_def[t]) {
                chosen = s;
                break;
            }
        }
        temp_slot[t] = static_cast<uint8_t>(chosen);
        slot_end[chosen] = last_use[t];
        if (chosen == used_temps) ++used_temps;
    }

    // 3. Allocate vertex temp register file:
    //   r[0..3]                 : position (gl_Position)
    //   r[4..7]                 : base color
    //   r[8..8+4*ntex-1]        : texcoords 0..ntex-1
    //   r[r_temps..+4*used-1]   : IR temporaries
    //   r[r_scr..+7]            : 8 scratch registers
    const uint8_t r_pos   = 0u;
    const uint8_t r_col   = 4u;
    const uint8_t r_tc    = 8u;
    const uint8_t r_temps = static_cast<uint8_t>(8u + 4u * cf.ntex);
    const uint8_t r_scr   = static_cast<uint8_t>(r_temps + used_temps * 4u);
    if (static_cast<uint32_t>(r_scr) + 8u > 116u) return false;

    auto append_v = [&](const UsseInsn& in) -> bool {
        if (out.ninsns >= kMaxVertInsns) return vfail(10u, out.ninsns);
        if (in.dst.bank == kUsseTemp && static_cast<uint32_t>(in.dst.num) + 1u > out.ntemps) {
            out.ntemps = static_cast<uint32_t>(in.dst.num) + 1u;
        }
        return usse_encode(in, out.code[out.ninsns++]);
    };
    auto emit_v = [&](UsseInsn in) -> bool {
        in.mask = 1u;
        in.skipinv = 0u;
        return append_v(in);
    };

    // Initialize position=(0,0,0,1), color=(1,1,1,1), texcoords=(0,0,0,1) so partial writes are clean.
    for (uint32_t c = 0u; c < 4u; ++c) {
        UsseInsn mv{};
        mv.op = kUsseMov;
        mv.dst = reg(kUsseTemp, static_cast<uint8_t>(r_pos + c));
        mv.src[1] = reg(kUsseConst, (c == 3u) ? kUsseCOne : kUsseCZero);
        if (!emit_v(mv)) return false;
    }
    for (uint32_t c = 0u; c < 4u; ++c) {
        UsseInsn mv{};
        mv.op = kUsseMov;
        mv.dst = reg(kUsseTemp, static_cast<uint8_t>(r_col + c));
        mv.src[1] = reg(kUsseConst, kUsseCOne);
        if (!emit_v(mv)) return false;
    }
    for (uint32_t t = 0u; t < cf.ntex; ++t) {
        for (uint32_t c = 0u; c < 4u; ++c) {
            UsseInsn mv{};
            mv.op = kUsseMov;
            mv.dst = reg(kUsseTemp, static_cast<uint8_t>(r_tc + t * 4u + c));
            mv.src[1] = reg(kUsseConst, (c == 3u) ? kUsseCOne : kUsseCZero);
            if (!emit_v(mv)) return false;
        }
    }

    auto out_reg_base = [&](uint32_t out_idx, uint8_t& base) -> bool {
        if (static_cast<int32_t>(out_idx) == pos_out) { base = r_pos; return true; }
        if (static_cast<int32_t>(out_idx) == col_out) { base = r_col; return true; }
        for (uint32_t t = 0u; t < cf.ntex; ++t) {
            if (static_cast<int32_t>(out_idx) == tex_out[t]) {
                base = static_cast<uint8_t>(r_tc + t * 4u);
                return true;
            }
        }
        return false;
    };

    auto load_src_comp = [&](const S::Src& s, uint32_t c, uint8_t scr_reg, UsseOperand& opnd) -> bool {
        const uint8_t sw = S::swz_comp(s.swizzle, c);
        if (s.file == S::File::kTemp) {
            opnd = reg(kUsseTemp, static_cast<uint8_t>(r_temps + temp_slot[s.index] * 4u + sw),
                       s.neg ? 1u : 0u, s.abs ? 1u : 0u);
            return true;
        }
        if (s.file == S::File::kInput) {
            opnd = reg(kUssePa, static_cast<uint8_t>(in_pa_base[s.index] + sw),
                       s.neg ? 1u : 0u, s.abs ? 1u : 0u);
            return true;
        }
        if (s.file == S::File::kOutput) {
            uint8_t ob = 0u;
            if (!out_reg_base(s.index, ob)) return false;
            opnd = reg(kUsseTemp, static_cast<uint8_t>(ob + sw), s.neg ? 1u : 0u, s.abs ? 1u : 0u);
            return true;
        }
        if (s.file == S::File::kConst) {
            if (out.nlimms >= kMaxVertLimms) return vfail(11u, out.nlimms);
            const uint32_t cb_dw = s.index * 4u + sw;
            if (cb_dw > 0xFFFFu || s.buf > 0xFFu) return false;
            const uint16_t insn_idx = static_cast<uint16_t>(out.ninsns);
            UsseInsn li{};
            li.op = kUsseLimm;
            li.dst = reg(kUsseTemp, scr_reg);
            li.imm = 0u;
            if (!emit_v(li)) return false;
            out.limms[out.nlimms++] = LimRef{insn_idx, static_cast<uint16_t>(cb_dw), static_cast<uint8_t>(s.buf)};
            opnd = reg(kUsseTemp, scr_reg, s.neg ? 1u : 0u, s.abs ? 1u : 0u);
            return true;
        }
        if (s.file == S::File::kImm && static_cast<size_t>(s.index) * 4u + sw < vs.imm.size()) {
            const uint32_t raw_bits = vs.imm[static_cast<size_t>(s.index) * 4u + sw];
            float v = 0.0f;
            __builtin_memcpy(&v, &raw_bits, sizeof(v));
            if (s.abs && v < 0.0f) v = -v;
            if (s.neg) v = -v;
            const uint32_t bits = f32_bits(v);
            if (bits == 0x00000000u) { opnd = reg(kUsseConst, kUsseCZero); return true; }
            if (bits == 0x3F800000u) { opnd = reg(kUsseConst, kUsseCOne); return true; }
            UsseInsn li{};
            li.op = kUsseLimm;
            li.dst = reg(kUsseTemp, scr_reg);
            li.imm = bits;
            if (!emit_v(li)) return false;
            opnd = reg(kUsseTemp, scr_reg);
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
        if (!emit_v(mx)) return false;
        UsseInsn mn{};
        mn.op = kUsseMin;
        mn.dst = reg(kUsseTemp, reg_num);
        mn.src[1] = reg(kUsseTemp, reg_num);
        mn.src[2] = reg(kUsseConst, kUsseCOne);
        return emit_v(mn);
    };

    auto ensure_s0_temp = [&](UsseOperand& opnd, uint8_t tmp_r) -> bool {
        if (opnd.bank == kUsseTemp || opnd.bank == kUssePa) return true;
        UsseInsn mv{};
        mv.op = kUsseMov;
        mv.dst = reg(kUsseTemp, tmp_r);
        mv.src[1] = reg(static_cast<UsseBank>(opnd.bank), opnd.num);
        if (!emit_v(mv)) return false;
        opnd.bank = kUsseTemp;
        opnd.num = tmp_r;
        return true;
    };

    struct IfFrame { uint32_t br_false_pc = 0u, br_end_pc = 0u; bool has_else = false; };
    struct LoopFrame { uint32_t start_pc = 0u; uint32_t break_pcs[8]{}; uint32_t nbreaks = 0u; };
    IfFrame   if_stack[16]{};
    uint32_t  if_sp = 0u;
    LoopFrame loop_stack[8]{};
    uint32_t  loop_sp = 0u;
    uint32_t  ret_pcs[16]{};
    uint32_t  nrets = 0u;
    bool      prev_was_br = false;

    auto emit_br = [&](uint8_t pred, int32_t offset, uint32_t& out_pc) -> bool {
        if (prev_was_br && (out.ninsns & 1u) != 0u) {
            UsseInsn nop{};
            nop.op = kUsseNop;
            if (!append_v(nop)) return false;
        }
        out_pc = out.ninsns;
        UsseInsn br{};
        br.op = kUsseBr;
        br.pred = pred;
        br.offset = offset;
        prev_was_br = true;
        return append_v(br);
    };
    auto patch_br = [&](uint32_t br_pc, uint8_t pred, uint32_t target_pc) -> bool {
        UsseInsn br{};
        br.op = kUsseBr;
        br.pred = pred;
        br.offset = static_cast<int32_t>(target_pc) - static_cast<int32_t>(br_pc);
        uint64_t w = 0u;
        if (!usse_encode(br, w)) return false;
        out.code[br_pc] = w;
        return true;
    };

    // 4. Lower vertex shader IR instructions.
    for (size_t i = 0; i < vs.code.size(); ++i) {
        const auto& ins = vs.code[i];
        if (ins.op == S::Op::kNop) continue;
        if (ins.op == S::Op::kRet) {
            if (if_sp > 0u || loop_sp > 0u) {
                if (nrets >= 16u) return false;
                uint32_t rpc = 0u;
                if (!emit_br(0u, 0, rpc)) return false;
                ret_pcs[nrets++] = rpc;
            }
            continue;
        }
        if (ins.op == S::Op::kIf) {
            if (if_sp >= 16u) return false;
            UsseOperand kc{};
            if (!load_src_comp(ins.src[0], 0u, static_cast<uint8_t>(r_scr + 4u), kc)) return false;
            if (kc.neg || kc.abs) {
                if (!ensure_s0_temp(kc, static_cast<uint8_t>(r_scr + 4u))) return false;
                UsseInsn m{};
                m.op = kUsseMad;
                m.dst = reg(kUsseTemp, static_cast<uint8_t>(r_scr + 4u));
                m.src[0] = kc;
                m.src[1] = reg(kUsseConst, kUsseCOne);
                m.src[2] = reg(kUsseConst, kUsseCZero);
                if (!emit_v(m)) return false;
                kc = reg(kUsseTemp, static_cast<uint8_t>(r_scr + 4u));
            }
            UsseInsn tst{};
            tst.op = kUsseTest;
            tst.mask = 1u;
            tst.skipinv = 0u;
            tst.test_type = kUsseTestTaz;
            tst.test_alu = kUsseTestAluAnd;
            tst.test_wr = 1u;
            tst.test_pdst = 0u;
            tst.dst = reg(kUsseTemp, static_cast<uint8_t>(r_scr + 5u));
            tst.src[1] = kc;
            tst.src[2] = kc;
            prev_was_br = false;
            if (!append_v(tst)) return false;
            uint32_t br_pc = 0u;
            if (!emit_br(1u, 0, br_pc)) return false;
            if_stack[if_sp++] = IfFrame{br_pc, 0u, false};
            continue;
        }
        if (ins.op == S::Op::kElse) {
            if (if_sp == 0u || if_stack[if_sp - 1u].has_else) return false;
            uint32_t br_end = 0u;
            if (!emit_br(0u, 0, br_end)) return false;
            auto& fr = if_stack[if_sp - 1u];
            if (!patch_br(fr.br_false_pc, 1u, out.ninsns)) return false;
            fr.br_end_pc = br_end;
            fr.has_else = true;
            continue;
        }
        if (ins.op == S::Op::kEndIf) {
            if (if_sp == 0u) return false;
            const auto& fr = if_stack[--if_sp];
            if (!patch_br(fr.has_else ? fr.br_end_pc : fr.br_false_pc, fr.has_else ? 0u : 1u, out.ninsns)) return false;
            continue;
        }
        if (ins.op == S::Op::kLoop) {
            if (loop_sp >= 8u) return false;
            loop_stack[loop_sp++] = LoopFrame{out.ninsns, {}, 0u};
            continue;
        }
        if (ins.op == S::Op::kBreak) {
            if (loop_sp == 0u || loop_stack[loop_sp - 1u].nbreaks >= 8u) return false;
            uint32_t bpc = 0u;
            if (!emit_br(0u, 0, bpc)) return false;
            auto& lf = loop_stack[loop_sp - 1u];
            lf.break_pcs[lf.nbreaks++] = bpc;
            continue;
        }
        if (ins.op == S::Op::kCont) {
            if (loop_sp == 0u) return false;
            uint32_t cpc = 0u;
            if (!emit_br(0u, 0, cpc)) return false;
            if (!patch_br(cpc, 0u, loop_stack[loop_sp - 1u].start_pc)) return false;
            continue;
        }
        if (ins.op == S::Op::kEndLoop) {
            if (loop_sp == 0u) return false;
            const auto lf = loop_stack[--loop_sp];
            uint32_t bpc = 0u;
            if (!emit_br(0u, 0, bpc)) return false;
            if (!patch_br(bpc, 0u, lf.start_pc)) return false;
            for (uint32_t b = 0u; b < lf.nbreaks; ++b) {
                if (!patch_br(lf.break_pcs[b], 0u, out.ninsns)) return false;
            }
            continue;
        }

        prev_was_br = false;

        // Skip writes to unconsumed VS outputs (e.g. fog coord when fog is disabled).
        uint8_t dbase = 0u;
        if (ins.dst.file == S::File::kTemp) {
            dbase = static_cast<uint8_t>(r_temps + temp_slot[ins.dst.index] * 4u);
        } else if (ins.dst.file == S::File::kOutput) {
            if (!out_reg_base(ins.dst.index, dbase)) continue;
        } else {
            return false;
        }

        if (ins.op == S::Op::kDp2 || ins.op == S::Op::kDp3 || ins.op == S::Op::kDp4) {
            const uint32_t ncomp = (ins.op == S::Op::kDp2) ? 2u : (ins.op == S::Op::kDp3 ? 3u : 4u);
            for (uint32_t c = 0u; c < ncomp; ++c) {
                UsseOperand a{}, b{};
                if (!load_src_comp(ins.src[0], c, static_cast<uint8_t>(r_scr + 1u), a)) return false;
                if (!load_src_comp(ins.src[1], c, static_cast<uint8_t>(r_scr + 2u), b)) return false;
                if (!ensure_s0_temp(a, static_cast<uint8_t>(r_scr + 1u))) return false;
                UsseInsn m{};
                m.op = kUsseMad;
                m.dst = reg(kUsseTemp, r_scr);
                m.src[0] = a;
                m.src[1] = b;
                m.src[2] = (c == 0u) ? reg(kUsseConst, kUsseCZero) : reg(kUsseTemp, r_scr);
                if (!emit_v(m)) return false;
            }
            if (ins.dst.sat && !emit_sat_clamp(r_scr)) return false;
            for (uint32_t c = 0u; c < 4u; ++c) {
                if (!((ins.dst.mask >> c) & 1u)) continue;
                UsseInsn mv{};
                mv.op = kUsseMov;
                mv.dst = reg(kUsseTemp, static_cast<uint8_t>(dbase + c));
                mv.src[1] = reg(kUsseTemp, r_scr);
                if (!emit_v(mv)) return false;
            }
            continue;
        }

        bool dst_aliases_src = false;
        const uint8_t nsrcs = S::op_info(ins.op).srcs;
        for (uint8_t s = 0u; s < nsrcs; ++s) {
            if (ins.src[s].file == ins.dst.file && ins.src[s].index == ins.dst.index) {
                dst_aliases_src = true;
                break;
            }
        }

        for (uint32_t c = 0u; c < 4u; ++c) {
            if (!((ins.dst.mask >> c) & 1u)) continue;
            const uint8_t cdst = dst_aliases_src ? static_cast<uint8_t>(r_scr + c)
                                                 : static_cast<uint8_t>(dbase + c);
            UsseOperand s0{}, s1{}, s2{};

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
                        if (!emit_v(m)) return false;
                    } else {
                        UsseInsn mv{};
                        mv.op = kUsseMov;
                        mv.dst = reg(kUsseTemp, cdst);
                        mv.src[1] = s0;
                        if (!emit_v(mv)) return false;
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
                        if (!emit_v(m)) return false;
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
                        if (!emit_v(m)) return false;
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
                        if (!emit_v(m)) return false;
                    }
                    break;

                case S::Op::kDiv:
                    if (!load_src_comp(ins.src[0], c, static_cast<uint8_t>(r_scr + 4u), s0)) return false;
                    if (!load_src_comp(ins.src[1], c, static_cast<uint8_t>(r_scr + 5u), s1)) return false;
                    {
                        UsseInsn rc{};
                        rc.op = kUsseRcp;
                        rc.dst = reg(kUsseTemp, static_cast<uint8_t>(r_scr + 6u));
                        rc.src[1] = s1;
                        if (!emit_v(rc)) return false;
                        if (!ensure_s0_temp(s0, static_cast<uint8_t>(r_scr + 4u))) return false;
                        UsseInsn m{};
                        m.op = kUsseMad;
                        m.dst = reg(kUsseTemp, cdst);
                        m.src[0] = s0;
                        m.src[1] = reg(kUsseTemp, static_cast<uint8_t>(r_scr + 6u));
                        m.src[2] = reg(kUsseConst, kUsseCZero);
                        if (!emit_v(m)) return false;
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
                        if (!emit_v(m)) return false;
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
                        if (!emit_v(m)) return false;
                    }
                    break;

                case S::Op::kSqrt:
                    if (!load_src_comp(ins.src[0], c, static_cast<uint8_t>(r_scr + 4u), s0)) return false;
                    {
                        UsseInsn rs{};
                        rs.op = kUsseRsq;
                        rs.dst = reg(kUsseTemp, static_cast<uint8_t>(r_scr + 5u));
                        rs.src[1] = s0;
                        if (!emit_v(rs)) return false;
                        UsseInsn rc{};
                        rc.op = kUsseRcp;
                        rc.dst = reg(kUsseTemp, cdst);
                        rc.src[1] = reg(kUsseTemp, static_cast<uint8_t>(r_scr + 5u));
                        if (!emit_v(rc)) return false;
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
                        if (!emit_v(sf)) return false;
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
                        if (!emit_v(sf)) return false;
                        if (!ensure_s0_temp(s0, static_cast<uint8_t>(r_scr + 4u))) return false;
                        UsseInsn sub{};
                        sub.op = kUsseMad;
                        sub.dst = reg(kUsseTemp, cdst);
                        sub.src[0] = s0;
                        sub.src[1] = reg(kUsseConst, kUsseCOne);
                        sub.src[2] = reg(kUsseTemp, static_cast<uint8_t>(r_scr + 5u), 1u, 0u);
                        if (!emit_v(sub)) return false;
                    }
                    break;

                case S::Op::kCeil:
                    if (!load_src_comp(ins.src[0], c, static_cast<uint8_t>(r_scr + 4u), s0)) return false;
                    {
                        UsseOperand neg_s0 = s0;
                        neg_s0.neg = neg_s0.neg ? 0u : 1u;
                        UsseInsn sf{};
                        sf.op = kUsseSubFlr;
                        sf.dst = reg(kUsseTemp, static_cast<uint8_t>(r_scr + 5u));
                        sf.src[1] = neg_s0;
                        sf.src[2] = neg_s0;
                        if (!emit_v(sf)) return false;
                        if (!ensure_s0_temp(s0, static_cast<uint8_t>(r_scr + 4u))) return false;
                        UsseInsn add{};
                        add.op = kUsseMad;
                        add.dst = reg(kUsseTemp, cdst);
                        add.src[0] = s0;
                        add.src[1] = reg(kUsseConst, kUsseCOne);
                        add.src[2] = reg(kUsseTemp, static_cast<uint8_t>(r_scr + 5u));
                        if (!emit_v(add)) return false;
                    }
                    break;

                case S::Op::kPow:
                    if (!load_src_comp(ins.src[0], c, static_cast<uint8_t>(r_scr + 4u), s0)) return false;
                    if (!load_src_comp(ins.src[1], c, static_cast<uint8_t>(r_scr + 5u), s1)) return false;
                    {
                        UsseInsn lg{};
                        lg.op = kUsseLog;
                        lg.dst = reg(kUsseTemp, static_cast<uint8_t>(r_scr + 6u));
                        lg.src[1] = s0;
                        if (!emit_v(lg)) return false;
                        UsseInsn ml{};
                        ml.op = kUsseMad;
                        ml.dst = reg(kUsseTemp, static_cast<uint8_t>(r_scr + 6u));
                        ml.src[0] = reg(kUsseTemp, static_cast<uint8_t>(r_scr + 6u));
                        ml.src[1] = s1;
                        ml.src[2] = reg(kUsseConst, kUsseCZero);
                        if (!emit_v(ml)) return false;
                        UsseInsn ex{};
                        ex.op = kUsseExp;
                        ex.dst = reg(kUsseTemp, cdst);
                        ex.src[1] = reg(kUsseTemp, static_cast<uint8_t>(r_scr + 6u));
                        if (!emit_v(ex)) return false;
                    }
                    break;

                case S::Op::kSlt:
                case S::Op::kSle:
                case S::Op::kSge:
                case S::Op::kSgt:
                case S::Op::kSeq:
                case S::Op::kSne: {
                    if (!load_src_comp(ins.src[0], c, static_cast<uint8_t>(r_scr + 4u), s0)) return false;
                    if (!load_src_comp(ins.src[1], c, static_cast<uint8_t>(r_scr + 5u), s1)) return false;
                    const bool swap_ab = (ins.op == S::Op::kSgt || ins.op == S::Op::kSle);
                    UsseOperand lhs = swap_ab ? s1 : s0;
                    UsseOperand rhs = swap_ab ? s0 : s1;
                    if (!ensure_s0_temp(lhs, static_cast<uint8_t>(r_scr + 4u))) return false;
                    rhs.neg = rhs.neg ? 0u : 1u;
                    UsseInsn diff{};
                    diff.op = kUsseMad;
                    diff.dst = reg(kUsseTemp, static_cast<uint8_t>(r_scr + 6u));
                    diff.src[0] = lhs;
                    diff.src[1] = reg(kUsseConst, kUsseCOne);
                    diff.src[2] = rhs;
                    if (!emit_v(diff)) return false;
                    UsseInsn all1{};
                    all1.op = kUsseLimm;
                    all1.dst = reg(kUsseTemp, static_cast<uint8_t>(r_scr + 7u));
                    all1.imm = 0xFFFFFFFFu;
                    if (!emit_v(all1)) return false;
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
                    if (!emit_v(mc)) return false;
                    break;
                }

                case S::Op::kSel: {
                    if (!load_src_comp(ins.src[0], c, static_cast<uint8_t>(r_scr + 4u), s0)) return false;
                    if (!load_src_comp(ins.src[1], c, static_cast<uint8_t>(r_scr + 5u), s1)) return false;
                    if (!load_src_comp(ins.src[2], c, static_cast<uint8_t>(r_scr + 6u), s2)) return false;
                    if (!ensure_s0_temp(s0, static_cast<uint8_t>(r_scr + 4u))) return false;
                    if (s1.neg || s1.abs) {
                        if (!ensure_s0_temp(s1, static_cast<uint8_t>(r_scr + 5u))) return false;
                        UsseInsn m{};
                        m.op = kUsseMad;
                        m.dst = reg(kUsseTemp, static_cast<uint8_t>(r_scr + 5u));
                        m.src[0] = s1; m.src[1] = reg(kUsseConst, kUsseCOne); m.src[2] = reg(kUsseConst, kUsseCZero);
                        if (!emit_v(m)) return false;
                        s1 = reg(kUsseTemp, static_cast<uint8_t>(r_scr + 5u));
                    }
                    if (s2.neg || s2.abs) {
                        if (!ensure_s0_temp(s2, static_cast<uint8_t>(r_scr + 6u))) return false;
                        UsseInsn m{};
                        m.op = kUsseMad;
                        m.dst = reg(kUsseTemp, static_cast<uint8_t>(r_scr + 6u));
                        m.src[0] = s2; m.src[1] = reg(kUsseConst, kUsseCOne); m.src[2] = reg(kUsseConst, kUsseCZero);
                        if (!emit_v(m)) return false;
                        s2 = reg(kUsseTemp, static_cast<uint8_t>(r_scr + 6u));
                    }
                    UsseInsn mc{};
                    mc.op = kUsseMovc;
                    mc.movc_type = 3u;
                    mc.movc_test = kUsseMovcTnz;
                    mc.dst = reg(kUsseTemp, cdst);
                    mc.src[0] = s0; mc.src[1] = s1; mc.src[2] = s2;
                    if (!emit_v(mc)) return false;
                    break;
                }

                case S::Op::kNot: {
                    if (!load_src_comp(ins.src[0], c, static_cast<uint8_t>(r_scr + 4u), s0)) return false;
                    UsseInsn all1{};
                    all1.op = kUsseLimm;
                    all1.dst = reg(kUsseTemp, static_cast<uint8_t>(r_scr + 5u));
                    all1.imm = 0xFFFFFFFFu;
                    if (!emit_v(all1)) return false;
                    UsseInsn x{};
                    x.op = kUsseXor;
                    x.dst = reg(kUsseTemp, cdst);
                    x.src[1] = s0;
                    x.src[2] = reg(kUsseTemp, static_cast<uint8_t>(r_scr + 5u));
                    if (!emit_v(x)) return false;
                    break;
                }

                case S::Op::kAnd:
                case S::Op::kOr:
                case S::Op::kXor: {
                    if (!load_src_comp(ins.src[0], c, static_cast<uint8_t>(r_scr + 4u), s0)) return false;
                    if (!load_src_comp(ins.src[1], c, static_cast<uint8_t>(r_scr + 5u), s1)) return false;
                    UsseInsn bw{};
                    bw.op = (ins.op == S::Op::kAnd) ? kUsseAnd :
                            (ins.op == S::Op::kOr)  ? kUsseOr : kUsseXor;
                    bw.dst = reg(kUsseTemp, cdst);
                    bw.src[1] = s0;
                    bw.src[2] = s1;
                    if (!emit_v(bw)) return false;
                    break;
                }

                default:
                    return vfail(12u, static_cast<uint32_t>(ins.op));
            }
            if (ins.dst.sat && !emit_sat_clamp(cdst)) return false;
        }

        if (dst_aliases_src) {
            for (uint32_t c = 0u; c < 4u; ++c) {
                if (!((ins.dst.mask >> c) & 1u)) continue;
                UsseInsn mv{};
                mv.op = kUsseMov;
                mv.dst = reg(kUsseTemp, static_cast<uint8_t>(dbase + c));
                mv.src[1] = reg(kUsseTemp, static_cast<uint8_t>(r_scr + c));
                if (!emit_v(mv)) return false;
            }
        }
    }

    if (if_sp != 0u || loop_sp != 0u) return false;
    for (uint32_t r = 0u; r < nrets; ++r) {
        if (!patch_br(ret_pcs[r], 0u, out.ninsns)) return false;
    }

    // 5. Vertex Epilogue:
    //   o[0..3]  = homogeneous clip-space position (x, y, z, w) for MTE clipping + viewport
    //   o[4..7]  = base color (R, G, B, A)
    //   o[8..]   = texcoords (u, v, 1.0f) per unit
    //   o[..vtx_out_floats-1] = 0.0f (zero unwritten slots so MTE never reads stale NaNs!)
    //   emitvtx.end.freep (emit_target = 5, emit_freep = 1, end = 1)
    for (uint32_t c = 0u; c < 4u; ++c) {
        UsseInsn mv{};
        mv.op = kUsseMov;
        mv.dst = reg(kUsseOut, static_cast<uint8_t>(c));
        mv.src[1] = reg(kUsseTemp, static_cast<uint8_t>(r_pos + c));
        if (!emit_v(mv)) return false;
    }
    for (uint32_t c = 0u; c < 4u; ++c) {
        if (!cf.color_unpacked_f32 && col_out >= 0) {
            if (!emit_sat_clamp(static_cast<uint8_t>(r_col + c))) return false;
        }
        UsseInsn mv{};
        mv.op = kUsseMov;
        mv.dst = reg(kUsseOut, static_cast<uint8_t>(4u + c));
        mv.src[1] = reg(kUsseTemp, static_cast<uint8_t>(r_col + c));
        if (!emit_v(mv)) return false;
    }
    for (uint32_t t = 0u; t < cf.ntex; ++t) {
        const uint8_t o_base = static_cast<uint8_t>(8u + t * 3u);
        const uint8_t t_base = static_cast<uint8_t>(r_tc + t * 4u);
        for (uint32_t c = 0u; c < 2u; ++c) {
            UsseInsn mv{};
            mv.op = kUsseMov;
            mv.dst = reg(kUsseOut, static_cast<uint8_t>(o_base + c));
            mv.src[1] = reg(kUsseTemp, static_cast<uint8_t>(t_base + c));
            if (!emit_v(mv)) return false;
        }
        UsseInsn w1{};
        w1.op = kUsseMov;
        w1.dst = reg(kUsseOut, static_cast<uint8_t>(o_base + 2u));
        w1.src[1] = reg(kUsseConst, kUsseCOne);
        if (!emit_v(w1)) return false;
    }
    const uint32_t written_out = 8u + cf.ntex * 3u;
    for (uint32_t k = written_out; k < out.vtx_out_floats; ++k) {
        UsseInsn z{};
        z.op = kUsseMov;
        z.dst = reg(kUsseOut, static_cast<uint8_t>(k));
        z.src[1] = reg(kUsseConst, kUsseCZero);
        if (!emit_v(z)) return false;
    }

    UsseInsn em{};
    em.op          = kUsseEmit;
    em.emit_target = 5u; // EURASIA_USE1_EMIT_TARGET_MTEVTX
    em.emit_freep  = 1u;
    em.end         = 1u;
    em.skipinv     = 0u;
    if (!append_v(em)) return false;

    // Add 4 registers of headroom for emitvtx staging (sgx_hwtcl.c:436), aligned to 4.
    out.ntemps = ((out.ntemps + 4u) + 3u) & ~3u;
    if (out.ntemps < 8u) out.ntemps = 8u;
    if (out.ntemps > 0x1FFu) return false;
    return usse_program_has_end(out.code, out.ninsns);
}

bool build_vert_mvp(uint16_t mvp_cb, uint16_t mvp_vec4,
                    uint8_t pos_in_idx, bool has_col, uint8_t col_in_idx, bool col_sat,
                    uint32_t ntex, const uint8_t* tex_in_idx,
                    bool color_unpacked_f32, CompiledVert& out) {
    out = {};
    if (ntex > kMaxFragTexUnits) return false;

    // Pack inputs tightly into pa[0..]: pos(4), optional col(4), optional tc[0..ntex-1](2 each).
    uint32_t pa_cur = 0u;
    out.in_idx[out.ninputs]    = pos_in_idx;
    out.in_pa_off[out.ninputs] = 0u;
    out.in_ncomp[out.ninputs]  = 4u;
    ++out.ninputs;
    pa_cur = 4u;

    uint8_t col_pa = 0xFFu;
    if (has_col) {
        col_pa = static_cast<uint8_t>(pa_cur);
        out.in_idx[out.ninputs]    = col_in_idx;
        out.in_pa_off[out.ninputs] = col_pa;
        out.in_ncomp[out.ninputs]  = 4u;
        ++out.ninputs;
        pa_cur += 4u;
    }
    uint8_t tex_pa[kMaxFragTexUnits]{};
    for (uint32_t t = 0u; t < ntex; ++t) {
        if (out.ninputs >= kMaxVertInputs) return false;
        tex_pa[t] = static_cast<uint8_t>(pa_cur);
        out.in_idx[out.ninputs]    = tex_in_idx[t];
        out.in_pa_off[out.ninputs] = tex_pa[t];
        out.in_ncomp[out.ninputs]  = 2u;
        ++out.ninputs;
        pa_cur += 2u;
    }
    out.vtx_in_floats  = record_floats(pa_cur);
    out.vtx_out_floats = record_floats(8u + 3u * (ntex ? ntex : 1u));
    if (!out.vtx_in_floats || out.vtx_in_floats > 32u || !out.vtx_out_floats) return false;

    auto emit_v = [&](UsseInsn in) -> bool {
        if (out.ninsns >= kMaxVertInsns) return false;
        in.mask = 1u;
        in.skipinv = 0u;
        return usse_encode(in, out.code[out.ninsns++]);
    };
    auto emit_limm = [&](uint8_t r_dst, uint16_t cb_dw) -> bool {
        if (out.nlimms >= kMaxVertLimms || out.ninsns >= kMaxVertInsns) return false;
        const uint16_t idx = static_cast<uint16_t>(out.ninsns);
        UsseInsn li{};
        li.op = kUsseLimm;
        li.dst = reg(kUsseTemp, r_dst);
        li.imm = 0u;
        if (!emit_v(li)) return false;
        out.limms[out.nlimms++] = LimRef{idx, cb_dw, static_cast<uint8_t>(mvp_cb)};
        return true;
    };

    // 1. o[0..3] = MVP * pa[0..3] using only r0..r3 (accumulators) + r4..r7 (interleaved LIMM scratch)!
    //    Interleaving r4..r7 hides the 4-cycle LIMM->FMAD dependency completely!
    for (uint32_t col = 0u; col < 4u; ++col) {
        for (uint32_t row = 0u; row < 4u; ++row) {
            if (!emit_limm(static_cast<uint8_t>(4u + row),
                           static_cast<uint16_t>((mvp_vec4 + col) * 4u + row))) {
                return false;
            }
        }
        for (uint32_t row = 0u; row < 4u; ++row) {
            UsseInsn m{};
            m.op     = kUsseMad;
            m.dst    = (col == 3u) ? reg(kUsseOut, static_cast<uint8_t>(row))
                                   : reg(kUsseTemp, static_cast<uint8_t>(row));
            m.src[0] = reg(kUssePa, static_cast<uint8_t>(col));
            m.src[1] = reg(kUsseTemp, static_cast<uint8_t>(4u + row));
            m.src[2] = (col == 0u) ? reg(kUsseConst, kUsseCZero)
                                   : reg(kUsseTemp, static_cast<uint8_t>(row));
            if (!emit_v(m)) return false;
        }
    }

    // 2. o[4..7] = base color (clamped to [0,1] if saturated or packed)
    for (uint32_t c = 0u; c < 4u; ++c) {
        if (!has_col) {
            UsseInsn mv{};
            mv.op = kUsseMov;
            mv.dst = reg(kUsseOut, static_cast<uint8_t>(4u + c));
            mv.src[1] = reg(kUsseConst, kUsseCOne);
            if (!emit_v(mv)) return false;
        } else if (col_sat || !color_unpacked_f32) {
            UsseInsn mx{};
            mx.op = kUsseMax;
            mx.dst = reg(kUsseTemp, static_cast<uint8_t>(c));
            mx.src[1] = reg(kUssePa, static_cast<uint8_t>(col_pa + c));
            mx.src[2] = reg(kUsseConst, kUsseCZero);
            if (!emit_v(mx)) return false;
            UsseInsn mn{};
            mn.op = kUsseMin;
            mn.dst = reg(kUsseOut, static_cast<uint8_t>(4u + c));
            mn.src[1] = reg(kUsseTemp, static_cast<uint8_t>(c));
            mn.src[2] = reg(kUsseConst, kUsseCOne);
            if (!emit_v(mn)) return false;
        } else {
            UsseInsn mv{};
            mv.op = kUsseMov;
            mv.dst = reg(kUsseOut, static_cast<uint8_t>(4u + c));
            mv.src[1] = reg(kUssePa, static_cast<uint8_t>(col_pa + c));
            if (!emit_v(mv)) return false;
        }
    }

    // 3. o[8..] = texcoords (u, v, 1.0f) + zero any unwritten padding up to vtx_out_floats
    for (uint32_t t = 0u; t < ntex; ++t) {
        const uint8_t ob = static_cast<uint8_t>(8u + t * 3u);
        for (uint32_t c = 0u; c < 2u; ++c) {
            UsseInsn mv{};
            mv.op = kUsseMov;
            mv.dst = reg(kUsseOut, static_cast<uint8_t>(ob + c));
            mv.src[1] = reg(kUssePa, static_cast<uint8_t>(tex_pa[t] + c));
            if (!emit_v(mv)) return false;
        }
        UsseInsn w1{};
        w1.op = kUsseMov;
        w1.dst = reg(kUsseOut, static_cast<uint8_t>(ob + 2u));
        w1.src[1] = reg(kUsseConst, kUsseCOne);
        if (!emit_v(w1)) return false;
    }
    const uint32_t written_out = 8u + ntex * 3u;
    for (uint32_t k = written_out; k < out.vtx_out_floats; ++k) {
        UsseInsn z{};
        z.op = kUsseMov;
        z.dst = reg(kUsseOut, static_cast<uint8_t>(k));
        z.src[1] = reg(kUsseConst, kUsseCZero);
        if (!emit_v(z)) return false;
    }

    // 4. emitvtx.end.freep
    UsseInsn em{};
    em.op          = kUsseEmit;
    em.emit_target = 5u;
    em.emit_freep  = 1u;
    em.end         = 1u;
    em.skipinv     = 0u;
    if (out.ninsns >= kMaxVertInsns || !usse_encode(em, out.code[out.ninsns++])) return false;

    out.ntemps = 12u; // 8 used (r0..r7) + 4 staging headroom
    return usse_program_has_end(out.code, out.ninsns);
}

void patch_vertex_uniforms(uint32_t* usse_buf, uint32_t byte_off,
                           const CompiledVert& cv,
                           const uint32_t* const* cbuf_ptrs,
                           const uint32_t* cbuf_dwords,
                           uint32_t ncbufs) {
    uint32_t* base = usse_buf + (byte_off / 4u);
    for (uint32_t i = 0u; i < cv.nlimms; ++i) {
        const LimRef& r = cv.limms[i];
        uint32_t bits = 0u;
        if (r.cb_buf < ncbufs && cbuf_ptrs[r.cb_buf] && r.cb_dword < cbuf_dwords[r.cb_buf]) {
            bits = cbuf_ptrs[r.cb_buf][r.cb_dword];
        }
        uint32_t* w = base + static_cast<uint32_t>(r.insn) * 2u;
        w[0] = (w[0] & ~0x001FFFFFu) | (bits & 0x001FFFFFu);
        w[1] = (w[1] & ~0x0003F1F0u)
             | (((bits >> 21) & 0x1Fu) << 4)
             | (((bits >> 26) & 0x3Fu) << 12);
    }
}

} // namespace pvr::sgx
