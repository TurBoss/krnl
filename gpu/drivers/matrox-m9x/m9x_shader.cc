// Matrox M9x: Programmable VS (with 25-slot viewport/clip tail) & FS 64-bit dual-scalar compilers
// Ported from René Rebe's Mesa M9x drivers (m9_vs_compile.c, m9_fs_compile.c, m9_passthrough.h, m9_draw.c).
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/matrox-m9x/m9x_internal.h"
#include "core/shader/ir.h"

namespace fb::m9x {

namespace {

// ---------------------------------------------------------------------------
// M9x shared 64-bit dual-scalar ISA (m9_vs_compile.h / m9_fs_compile.c)
// ---------------------------------------------------------------------------
constexpr uint32_t kNone     = 0x7Fu;
constexpr uint32_t kStopW0   = 0xFFFF801Cu;
constexpr uint32_t kStopW1   = 0xA01FC00Fu;
constexpr uint32_t kFsOutReg = 0x2Du; // MRT target p = 0x2D + 4 * p

constexpr uint32_t kOpMov      = 0xA2803F00u;
constexpr uint32_t kOpMovK     = 0xA2803300u;
constexpr uint32_t kOpMulRK    = 0xA0200010u;
constexpr uint32_t kOpMulRR    = 0xAC200000u;
constexpr uint32_t kOpMadRKR   = 0xA0400C00u;
constexpr uint32_t kOpAddRR    = 0xAC800C00u;
constexpr uint32_t kOpNeg      = 0xA2A03F00u;
constexpr uint32_t kOpFract    = 0xA2800F00u;
constexpr uint32_t kOpFloor    = 0xA2800CC0u;
constexpr uint32_t kOpCeil     = 0xA2800C00u;
constexpr uint32_t kOpMinMax   = 0xA3200D50u;
constexpr uint32_t kOpSel      = 0xAF400C00u;
constexpr uint32_t kOpDotRR    = 0xADA00C00u;
constexpr uint32_t kOpRcpSeed  = 0xAE203000u;
constexpr uint32_t kOpRcpRes   = 0x8C26AC10u;
constexpr uint32_t kOpRcpStep  = 0xA2600F00u;
constexpr uint32_t kOpRsqShuf  = 0xA28FFC00u;
constexpr uint32_t kOpRsqSeed  = 0x9E26B090u;
constexpr uint32_t kOpRsqMul   = 0xAC2FCD00u;
constexpr uint32_t kOpRsqStep  = 0xA2603F00u;
constexpr uint32_t kOpExp2Seed = 0x9E851D40u;
constexpr uint32_t kOpExp2Poly = 0x982082D0u;
constexpr uint32_t kOpExp2Step = 0xA2600CF0u;
constexpr uint32_t kOpExp2Scl  = 0xAC2FC0C0u;
constexpr uint32_t kOpKill     = 0xA2800010u;
constexpr uint32_t kOpDeriv    = 0xAC800000u;

// Vendor 25-slot VS viewport/perspective-divide/clip-code tail (m9_passthrough.h slots 14..38).
constexpr uint32_t kVsTailWords[50] = {
    0xE0488F5Cu, 0x9001405Fu, 0x3FFF8C1Du, 0xAE3FF200u, 0xFFC1111Cu, 0xA29FFF1Fu,
    0x233F89BCu, 0x8C26AF10u, 0x82448C1Du, 0xA2634F01u, 0xFFC0151Cu, 0xA29FFF1Fu,
    0x233F84BCu, 0x8C26AF10u, 0xFFC0971Cu, 0xA29FFF1Fu, 0x8102041Du, 0xA2634F01u,
    0x013F851Cu, 0xAC3FC100u, 0x213F9C1Du, 0xAC3FC000u, 0xFFC21B1Eu, 0xA29FFF0Fu,
    0xE145861Cu, 0xB042415Fu, 0xE7061B1Du, 0xB042800Fu, 0xFFC3191Cu, 0xAE9FCFDFu,
    0xFFFFA11Cu, 0xA284330Fu, 0xE07F871Cu, 0xA02481DFu, 0xE07F8A1Cu, 0xA024C1DFu,
    0xE010881Cu, 0x8C01CD10u, 0x40040B3Cu, 0x8C01CDD1u, 0xE0088E5Cu, 0x9001405Fu,
    0x20458D5Cu, 0x8C01CF10u, 0xC3C70A1Du, 0xEDA40C01u, 0x437F9D1Cu, 0xAF454071u,
    0xBFFFA11Cu, 0xAC8401C3u,
};

constexpr uint32_t kMaxSlots = 128u;
constexpr uint32_t kMaxConstPairs = 63u;
constexpr uint32_t kMaxFsPasses = 4u;
constexpr uint32_t kSinglePassSlotLimit = 48u;

inline uint32_t w0_make(uint32_t a, uint32_t b, uint32_t cf, uint32_t d, uint32_t cls, uint32_t op0) {
    return ((a & 7u) << 29) | ((b & 0x7Fu) << 22) | ((cf & 0x7Fu) << 15) |
           ((d & 0x7Fu) << 8) | ((cls & 7u) << 5) | (op0 & 0x1Fu);
}

inline uint32_t w1_make(uint32_t base, uint32_t e, uint32_t a) {
    return base | ((e & 0x7Fu) << 14) | ((a & 0x7Fu) >> 3);
}

struct M9xFsPass {
    uint32_t first_slot = 0u;
    uint32_t slot_count = 0u;
    uint32_t tex_mask = 0u;
    bool     writes_record = false;
    bool     reads_record = false;
};

struct M9xShader {
    gpu::shader::Stage stage = gpu::shader::Stage::kVertex;
    uint32_t code[kMaxSlots * 2u]{};
    uint32_t slots = 0u;
    uint32_t const_pairs[kMaxConstPairs][2]{};
    uint32_t const_count = 0u;
    uint32_t max_cb0_vec4 = 0u;
    uint32_t in_count = 0u;
    uint32_t tex_mask = 0u;
    bool     has_kill = false;
    uint32_t pass_count = 1u;
    M9xFsPass passes[kMaxFsPasses]{};
};

bool emit_slot(M9xShader& sh, uint32_t w0, uint32_t w1) {
    if (sh.slots + 1u >= kMaxSlots) return false;
    sh.code[sh.slots * 2u + 0u] = w0;
    sh.code[sh.slots * 2u + 1u] = w1;
    ++sh.slots;
    return true;
}

int add_const_pair(M9xShader& sh, uint32_t lo, uint32_t hi) {
    for (uint32_t i = 0; i < sh.const_count; ++i) {
        if (sh.const_pairs[i][0] == lo && sh.const_pairs[i][1] == hi) return static_cast<int>(i);
    }
    if (sh.const_count >= kMaxConstPairs) return -1;
    const uint32_t idx = sh.const_count++;
    sh.const_pairs[idx][0] = lo;
    sh.const_pairs[idx][1] = hi;
    return static_cast<int>(idx);
}

uint32_t temp_reg_pair(uint32_t t, uint32_t lane) {
    static constexpr uint8_t kSafe[16] = {
        0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B,
        0x0C, 0x0D, 0x0E, 0x0F, 0x10, 0x12, 0x14, 0x16,
    };
    return kSafe[((t & 7u) * 2u + (lane & 1u)) & 15u];
}

// Constant pair index skipping pairs 9..21 (owned by the 25-slot VS viewport/clip tail).
uint32_t vs_const_pair_idx(uint32_t idx, bool is_vs) {
    return (is_vs && idx >= 9u) ? (idx + 13u) : idx;
}

bool compile_m9x_ir(const gpu::shader::Module& ir, M9xShader& sh) {
    using namespace gpu::shader;
    if (ir.temps > 8u || ir.inputs.size() > 8u || ir.outputs.size() > 8u) return false;
    sh.stage = ir.stage;
    sh.in_count = static_cast<uint32_t>(ir.inputs.size());
    const bool is_vs = (ir.stage == Stage::kVertex);

    auto map_io_reg = [&](File f, uint32_t idx, uint32_t lane) -> int {
        if (f == File::kTemp) {
            if (idx >= 8u) return -1;
            return static_cast<int>(temp_reg_pair(idx, lane));
        }
        if (f == File::kInput) {
            if (idx >= ir.inputs.size()) return -1;
            if (is_vs) return static_cast<int>(0x46u + (idx & 3u) * 8u + lane);
            return static_cast<int>(0x1Au + ((idx & 2u) * 2u) + lane);
        }
        if (f == File::kOutput) {
            if (idx >= ir.outputs.size()) return -1;
            if (is_vs) {
                if (ir.outputs[idx].sem == Sem::kPosition) return static_cast<int>(lane); // r00/r01
                return static_cast<int>(lane == 0u ? 0x02u : 0x13u);
            }
            // MRT routing: target p -> 0x2D + 4 * p (m9_fs_compile.c: color_dest).
            return static_cast<int>((kFsOutReg + (ir.outputs[idx].index & 3u) * 4u) & 0x7Fu);
        }
        return -1;
    };

    auto resolve_src_reg = [&](const Src& s, uint32_t lane, uint32_t& reg_out,
                               uint32_t& swz_out, bool& is_const_out, uint32_t& cidx_out) -> bool {
        if (s.rel != kNoRel || s.abs) return false;
        const uint8_t c0 = swz_comp(s.swizzle, static_cast<uint8_t>(lane * 2u));
        const uint8_t c1 = swz_comp(s.swizzle, static_cast<uint8_t>(lane * 2u + 1u));
        swz_out = ((c0 & 1u) << 1) | (c1 & 1u);
        const uint32_t src_lane = (c0 >> 1) & 1u;

        if (s.file == File::kImm) {
            if (s.index * 4u + 3u >= ir.imm.size()) return false;
            const uint32_t lo = ir.imm[s.index * 4u + c0];
            const uint32_t hi = ir.imm[s.index * 4u + c1];
            const int ci = add_const_pair(sh, lo, hi);
            if (ci < 0) return false;
            const uint32_t mapped = vs_const_pair_idx(static_cast<uint32_t>(ci), is_vs);
            if (mapped >= kMaxConstPairs) return false;
            is_const_out = true;
            cidx_out = mapped;
            swz_out = (lo == hi) ? 0u : 1u;
            return true;
        }
        if (s.file == File::kConst) {
            if (s.buf != 0u) return false;
            if (s.index + 1u > sh.max_cb0_vec4) sh.max_cb0_vec4 = s.index + 1u;
            const uint32_t base_pair = vs_const_pair_idx(s.index * 2u + src_lane, is_vs);
            if (base_pair >= kMaxConstPairs) return false;
            is_const_out = true;
            cidx_out = base_pair;
            return true;
        }
        const int r = map_io_reg(s.file, s.index, src_lane);
        if (r < 0) return false;
        is_const_out = false;
        reg_out = static_cast<uint32_t>(r);
        return true;
    };

    for (uint32_t i = 0; i < ir.code.size(); ++i) {
        const Inst& ins = ir.code[i];
        if (ins.op == Op::kNop || ins.op == Op::kRet) continue;
        if (ins.op == Op::kTex) {
            if (is_vs || ins.unit >= 8u) return false;
            sh.tex_mask |= (1u << ins.unit);
            continue;
        }
        if (ins.op == Op::kKill) {
            if (is_vs) return false;
            uint32_t r0 = 0, sw0 = 1, c0 = 0;
            bool k0 = false;
            if (ins.src[0].file != File::kNone) {
                if (!resolve_src_reg(ins.src[0], 0u, r0, sw0, k0, c0) || k0) return false;
                if (!emit_slot(sh, w0_make(kNone, kNone, r0, kNone, 0u, 0x1Cu),
                               w1_make(kOpKill | (sw0 << 4), kNone, kNone))) return false;
            } else {
                if (!emit_slot(sh, w0_make(kNone, kNone, kNone, kNone, 0u, 0x1Cu),
                               w1_make(kOpKill, kNone, kNone))) return false;
            }
            sh.has_kill = true;
            continue;
        }

        for (int l = 1; l >= 0; --l) {
            const uint32_t lane = static_cast<uint32_t>(l);
            const uint32_t lmask = (ins.dst.mask >> (lane * 2u)) & 3u;
            if (lmask == 0u) continue;
            const uint32_t op0 = (lmask == 3u) ? 0x1Cu : (lmask == 1u ? 0x1Du : 0x1Eu);
            const int dst = map_io_reg(ins.dst.file, ins.dst.index, lane);
            if (dst < 0) return false;

            uint32_t r0 = 0, sw0 = 1, c0 = 0;
            uint32_t r1 = 0, sw1 = 1, c1 = 0;
            uint32_t r2 = 0, sw2 = 1, c2 = 0;
            bool k0 = false, k1 = false, k2 = false;

            switch (ins.op) {
                case Op::kMov:
                    if (!resolve_src_reg(ins.src[0], lane, r0, sw0, k0, c0)) return false;
                    if (k0) {
                        if (!emit_slot(sh, w0_make(kNone, kNone, kNone, dst, 0u, op0),
                                       w1_make(kOpMovK | (sw0 << 4), c0, kNone))) return false;
                    } else {
                        const uint32_t opw = ins.src[0].neg ? kOpNeg : kOpMov;
                        if (!emit_slot(sh, w0_make(kNone, kNone, r0, dst, 0u, op0),
                                       w1_make(opw | (sw0 << 4), kNone, kNone))) return false;
                    }
                    break;
                case Op::kFract:
                case Op::kFloor:
                case Op::kCeil: {
                    if (!resolve_src_reg(ins.src[0], lane, r0, sw0, k0, c0) || k0) return false;
                    const uint32_t opw = (ins.op == Op::kFract) ? kOpFract
                                       : (ins.op == Op::kFloor) ? kOpFloor : kOpCeil;
                    if (!emit_slot(sh, w0_make(kNone, kNone, r0, dst, 0u, op0),
                                   w1_make(opw | (sw0 << 4), kNone, kNone))) return false;
                    break;
                }
                case Op::kRcp:
                    // Seed + residual + Newton-Raphson refinement (m9_vs_compile.h).
                    if (!resolve_src_reg(ins.src[0], lane, r0, sw0, k0, c0) || k0) return false;
                    if (!emit_slot(sh, w0_make(kNone, kNone, r0, 0x18u, 0u, op0),
                                   w1_make(kOpRcpSeed, kNone, kNone)) ||
                        !emit_slot(sh, w0_make(r0, 0x18u, kNone, 0x1Au, 5u, op0),
                                   w1_make(kOpRcpRes, 0u, r0)) ||
                        !emit_slot(sh, w0_make(0x18u, 0x1Au, kNone, dst, 0u, op0),
                                   w1_make(kOpRcpStep, kNone, 0x18u))) return false;
                    break;
                case Op::kRsq:
                    if (!resolve_src_reg(ins.src[0], lane, r0, sw0, k0, c0) || k0) return false;
                    if (!emit_slot(sh, w0_make(kNone, kNone, r0, 0x18u, 0u, op0),
                                   w1_make(kOpRsqShuf, kNone, kNone)) ||
                        !emit_slot(sh, w0_make(kNone, 0x18u, kNone, 0x1Au, 0u, op0),
                                   w1_make(kOpRsqSeed, 0u, kNone)) ||
                        !emit_slot(sh, w0_make(0x18u, 0x1Au, kNone, 0x18u, 0u, op0),
                                   w1_make(kOpRsqMul, kNone, 0x18u)) ||
                        !emit_slot(sh, w0_make(0x1Au, 0x18u, kNone, dst, 0u, op0),
                                   w1_make(kOpRsqStep, kNone, 0x1Au))) return false;
                    break;
                case Op::kExp2:
                case Op::kLog2:
                    if (!resolve_src_reg(ins.src[0], lane, r0, sw0, k0, c0) || k0) return false;
                    if (!emit_slot(sh, w0_make(kNone, kNone, r0, 0x18u, 0u, op0),
                                   w1_make(kOpExp2Seed, 0u, kNone)) ||
                        !emit_slot(sh, w0_make(kNone, 0x18u, 0u, 0x1Au, 0u, op0),
                                   w1_make(kOpExp2Poly, 0u, kNone)) ||
                        !emit_slot(sh, w0_make(kNone, 0x1Au, 0x18u, 0x1Au, 0u, op0),
                                   w1_make(kOpExp2Step, 0u, kNone)) ||
                        !emit_slot(sh, w0_make(0x18u, 0x1Au, kNone, dst, 0u, op0),
                                   w1_make(kOpExp2Scl, 0u, 0x18u))) return false;
                    break;
                case Op::kDdx:
                case Op::kDdy: {
                    if (is_vs || !resolve_src_reg(ins.src[0], lane, r0, sw0, k0, c0) || k0) return false;
                    const uint32_t axis_cls = (ins.op == Op::kDdx) ? 1u : 2u;
                    if (!emit_slot(sh, w0_make(r0, kNone, r0, dst, axis_cls, op0),
                                   w1_make(kOpDeriv | (sw0 << 4), kNone, r0))) return false;
                    break;
                }
                case Op::kMul:
                    if (!resolve_src_reg(ins.src[0], lane, r0, sw0, k0, c0) ||
                        !resolve_src_reg(ins.src[1], lane, r1, sw1, k1, c1)) return false;
                    if (k0 && !k1) {
                        if (!emit_slot(sh, w0_make(kNone, r1, kNone, dst, 0u, op0),
                                       w1_make(kOpMulRK | (sw0 << 8) | (sw1 << 6), c0, kNone))) return false;
                    } else if (k1 && !k0) {
                        if (!emit_slot(sh, w0_make(kNone, r0, kNone, dst, 0u, op0),
                                       w1_make(kOpMulRK | (sw1 << 8) | (sw0 << 6), c1, kNone))) return false;
                    } else if (!k0 && !k1) {
                        if (!emit_slot(sh, w0_make(r0, r1, kNone, dst, 0u, op0),
                                       w1_make(kOpMulRR | (sw0 << 8) | (sw1 << 6), kNone, r0))) return false;
                    } else {
                        return false;
                    }
                    break;
                case Op::kAdd: {
                    if (!resolve_src_reg(ins.src[0], lane, r0, sw0, k0, c0) ||
                        !resolve_src_reg(ins.src[1], lane, r1, sw1, k1, c1) || k0 || k1) return false;
                    const uint32_t neg_bits = (ins.src[1].neg ? (1u << 6) : 0u) |
                                              (ins.src[0].neg ? (1u << 7) : 0u);
                    if (!emit_slot(sh, w0_make(r0, kNone, r1, dst, 0u, op0),
                                   w1_make(kOpAddRR | neg_bits | (sw1 << 4), kNone, r0))) return false;
                    break;
                }
                case Op::kMad:
                    if (!resolve_src_reg(ins.src[0], lane, r0, sw0, k0, c0) ||
                        !resolve_src_reg(ins.src[1], lane, r1, sw1, k1, c1) ||
                        !resolve_src_reg(ins.src[2], lane, r2, sw2, k2, c2)) return false;
                    if (!k0 && k1 && !k2) {
                        if (!emit_slot(sh, w0_make(kNone, r0, r2, dst, 0u, op0),
                                       w1_make(kOpMadRKR | (sw1 << 8) | (sw0 << 6) | (sw2 << 4), c1, kNone)))
                            return false;
                    } else if (!k0 && !k1 && !k2) {
                        if (!emit_slot(sh, w0_make(r0, r1, kNone, 0x18u, 0u, 0x1Cu),
                                       w1_make(kOpMulRR | (sw0 << 8) | (sw1 << 6), kNone, r0)) ||
                            !emit_slot(sh, w0_make(0x18u, kNone, r2, dst, 0u, op0),
                                       w1_make(kOpAddRR | (sw2 << 4), kNone, 0x18u))) return false;
                    } else {
                        return false;
                    }
                    break;
                case Op::kDp3:
                case Op::kDp4:
                    if (!resolve_src_reg(ins.src[0], lane, r0, sw0, k0, c0) ||
                        !resolve_src_reg(ins.src[1], lane, r1, sw1, k1, c1) || k0 || k1) return false;
                    if (!emit_slot(sh, w0_make(r0, r1, r0, dst, 0u, op0),
                                   w1_make(kOpDotRR, kNone, r0))) return false;
                    break;
                case Op::kMin:
                case Op::kMax: {
                    if (!resolve_src_reg(ins.src[0], lane, r0, sw0, k0, c0) ||
                        !resolve_src_reg(ins.src[1], lane, r1, sw1, k1, c1) || k0 || !k1) return false;
                    const uint32_t cls = (ins.op == Op::kMin) ? 2u : 3u;
                    if (!emit_slot(sh, w0_make(kNone, r0, c1, dst, cls, op0),
                                   w1_make(kOpMinMax, kNone, kNone))) return false;
                    break;
                }
                case Op::kSel:
                    if (!resolve_src_reg(ins.src[0], lane, r0, sw0, k0, c0) ||
                        !resolve_src_reg(ins.src[1], lane, r1, sw1, k1, c1) ||
                        !resolve_src_reg(ins.src[2], lane, r2, sw2, k2, c2) || k0 || k1 || k2) return false;
                    if (!emit_slot(sh, w0_make(r0, r1, r2, dst, 0u, op0),
                                   w1_make(kOpSel, kNone, r0))) return false;
                    break;
                default:
                    return false;
            }
        }
    }

    // Append verbatim 25-slot vendor VS viewport/perspective-divide/clip tail (m9_passthrough.h).
    if (is_vs) {
        for (uint32_t i = 0; i < 50u; i += 2u) {
            if (!emit_slot(sh, kVsTailWords[i], kVsTailWords[i + 1u])) return false;
        }
    }

    // Append canonical M9x STOP pair.
    if (!emit_slot(sh, kStopW0, kStopW1)) return false;

    // Multi-pass FS splitting (m9_draw.c / m9_fs_compile.c):
    // Split when an FS uses >4 texture units OR exceeds single-pass slot budget.
    if (!is_vs) {
        const bool need_split = ((sh.tex_mask >> 4) != 0u) || (sh.slots > kSinglePassSlotLimit);
        if (need_split) {
            const uint32_t body_slots = sh.slots > 1u ? (sh.slots - 1u) : 1u;
            uint32_t np = (body_slots + kSinglePassSlotLimit - 1u) / kSinglePassSlotLimit;
            if ((sh.tex_mask >> 4) != 0u && np < 2u) np = 2u;
            if (np > kMaxFsPasses) np = kMaxFsPasses;
            sh.pass_count = np;
            const uint32_t per = (body_slots + np - 1u) / np;
            for (uint32_t p = 0; p < np; ++p) {
                const uint32_t start = p * per;
                const uint32_t end = (p + 1u == np) ? sh.slots : ((start + per < body_slots) ? (start + per) : body_slots);
                sh.passes[p].first_slot = start;
                sh.passes[p].slot_count = end > start ? (end - start) : 1u;
                sh.passes[p].tex_mask = (p == 0u) ? (sh.tex_mask & 0xFu) : ((sh.tex_mask >> (4u * p)) & 0xFu);
                sh.passes[p].writes_record = (p + 1u < np);
                sh.passes[p].reads_record = (p > 0u);
            }
        } else {
            sh.pass_count = 1u;
            sh.passes[0] = M9xFsPass{0u, sh.slots, sh.tex_mask & 0xFu, false, false};
        }
    }
    return sh.slots > 1u;
}

bool upload_m9x_pass(M9xDev& d, const M9xShader& sh, uint32_t first_slot, uint32_t slot_count, uint32_t base_addr) {
    for (uint32_t s = 0; s < slot_count; ++s) {
        const uint32_t pair = s % 8u;
        const uint32_t block = s / 8u;
        const uint32_t idx = first_slot + s;
        if (!cmd_put(d, hw_hdr3(0x8Fu, 0x90u + 2u * pair, 0x91u + 2u * pair)) ||
            !cmd_put(d, base_addr + block * 0x40u) ||
            !cmd_put(d, sh.code[idx * 2u + 0u]) ||
            !cmd_put(d, sh.code[idx * 2u + 1u])) return false;
    }
    for (uint32_t c = 0; c < sh.const_count; ++c) {
        const uint32_t pair = c % 8u;
        const uint32_t block = c / 8u;
        if (!cmd_put(d, hw_hdr3(0x8Fu, 0x90u + 2u * pair, 0x91u + 2u * pair)) ||
            !cmd_put(d, 0xC0000680u + block * 0x40u) ||
            !cmd_put(d, sh.const_pairs[c][0]) ||
            !cmd_put(d, sh.const_pairs[c][1])) return false;
    }
    return true;
}

bool upload_m9x_program(M9xDev& d, const M9xShader& sh, uint32_t base_addr) {
    return upload_m9x_pass(d, sh, 0u, sh.slots, base_addr);
}

uint32_t f2u_sh(float f) {
    uint32_t u = 0;
    __builtin_memcpy(&u, &f, sizeof(u));
    return u;
}

} // namespace

gpu::pipe::Shader* pipe_shader_create(FbDev*, const gpu::shader::Module& ir) {
    if (ir.stage != gpu::shader::Stage::kVertex && ir.stage != gpu::shader::Stage::kFragment) {
        return nullptr;
    }
    auto* sh = new M9xShader{};
    if (!sh) return nullptr;
    if (!compile_m9x_ir(ir, *sh)) {
        delete sh;
        return nullptr;
    }
    return reinterpret_cast<gpu::pipe::Shader*>(sh);
}

void pipe_shader_destroy(FbDev*, gpu::pipe::Shader* sh) {
    delete reinterpret_cast<M9xShader*>(sh);
}

bool pipe_draw_supported(FbDev* self, const gpu::pipe::State& st, const gpu::pipe::Draw& draw) {
    auto* d = reinterpret_cast<M9xDev*>(self);
    if (!d || !d->engine_ok || d->hung) return false;
    if (!st.vs || !st.fs || !st.color[0].valid()) return false;
    if (draw.prim != abi::PipePrim::kTriangles || draw.instances > 1u) return false;
    if (st.gs || st.tcs || st.tes) return false;
    return true;
}

bool pipe_draw(FbDev* self, gpu::pipe::State& st, const gpu::pipe::Draw& draw) {
    auto* d = reinterpret_cast<M9xDev*>(self);
    if (!pipe_draw_supported(self, st, draw)) return false;
    if (draw.count < 3u) return true;
    if (!ensure_3d_context(*d)) return false;

    const auto* vs = reinterpret_cast<const M9xShader*>(st.vs);
    const auto* fs = reinterpret_cast<const M9xShader*>(st.fs);

    // Patch live viewport scale/offset into sys_vram constant span (pairs 11..14) + CB0 uniforms.
    volatile uint32_t* sys = d->base.pixels + (d->sys_vram >> 2);
    sys[22] = abi::cpu_to_le32(f2u_sh(st.vp.w * 0.5f));
    sys[23] = abi::cpu_to_le32(f2u_sh(-st.vp.h * 0.5f));
    sys[26] = abi::cpu_to_le32(f2u_sh(st.vp.x + st.vp.w * 0.5f));
    sys[27] = abi::cpu_to_le32(f2u_sh(st.vp.y + st.vp.h * 0.5f));
    if (vs->max_cb0_vec4 > 0u && st.cb[0][0].cpu && st.cb[0][0].bytes >= 16u) {
        const uint32_t ndw = (st.cb[0][0].bytes / 4u) < 36u ? (st.cb[0][0].bytes / 4u) : 36u;
        const auto* src = reinterpret_cast<const uint32_t*>(st.cb[0][0].cpu);
        for (uint32_t i = 0; i < ndw; ++i) sys[i] = abi::cpu_to_le32(src[i]);
    }
    mb();

    if (!cmd_begin(*d)) return false;
    d->state_2d_loaded = false;

    // 1. Pass 1 (Preprocessing): open transition block, upload VS + 25-slot tail, bind 4 transient streams.
    const uint32_t pre_len_idx = d->cmd_len + 3u;
    const uint32_t pre_pro[6] = {
        hw_hdr3(0xE6u, 0xE6u, 0xE6u), kTransitionOpen, kTransitionFirst, kTransitionLength,
        hw_hdr1(0xE6u), kTransitionStart,
    };
    for (uint32_t cw : pre_pro) if (!cmd_put(*d, cw)) return false;
    if (!upload_m9x_program(*d, *vs, 0x80000000u)) return false;

    const uint32_t vb0 = static_cast<uint32_t>(st.vb[0].mem.vram);
    const uint32_t stride = st.vb[0].stride ? st.vb[0].stride : 16u;
    const uint32_t pre_state[] = {
        hw_hdr(0xB0u, 0xB2u, 0xB4u, 0xB8u),
            (d->transient_vram + 0u * kTransientView) | kTagLocal,
            (d->transient_vram + 3u * kTransientView) | kTagLocal,
            (d->transient_vram + 1u * kTransientView) | kTagLocal,
            (d->transient_vram + 2u * kTransientView) | kTagLocal,
        hw_hdr2(0x00u, 0x10u), vb0 | kTagLocal, stride | (stride << 16),
        hw_hdr3(0x8Cu, 0x8Du, 0x8Eu), 0x00501800u, d->sys_vram | kTagLocal, (d->sys_vram + 192u) | kTagLocal,
        hw_hdr1(0x6Cu), (d->sys_vram + 0x300u) | kTagLocal,
    };
    for (uint32_t cw : pre_state) if (!cmd_put(*d, cw)) return false;

    const uint32_t pre_draw_at = d->cmd_len;
    if (!cmd_put(*d, kDrawNumericHdr) || !cmd_put(*d, draw.first) ||
        !cmd_put(*d, 0x20000000u | (draw.count & 0x0FFFFFFFu))) return false;
    d->cmd_cpu[pre_len_idx] = abi::cpu_to_le32(kTransitionLength | ((pre_draw_at - (pre_len_idx - 3u)) & 0xFFFFu));
    const uint32_t epilogue[6] = {
        hw_hdr1(0xE6u), kTransitionEnd,
        hw_hdr3(0xE6u, 0x44u, 0x44u), kTransitionPublish, kTransitionPublish, kTransitionPublish,
    };
    for (uint32_t cw : epilogue) if (!cmd_put(*d, cw)) return false;

    // Inter-pass dependency step.
    const uint32_t dep_tok = d->token_hw;
    if (!cmd_put(*d, hw_hdr2(0xE6u, 0xE3u)) || !cmd_put(*d, kE6Step) || !cmd_put(*d, dep_tok) ||
        !cmd_put(*d, hw_hdr1(0x43u)) || !cmd_put(*d, dep_tok)) return false;

    // 2. Pass 2..N (Raster passes): supports multi-pass FS splitting via record_vram!
    const uint32_t npass = fs->pass_count > 0u ? fs->pass_count : 1u;
    for (uint32_t p = 0; p < npass; ++p) {
        const M9xFsPass& fp = fs->passes[p];
        const uint32_t rast_len_idx = d->cmd_len + 3u;
        const uint32_t rast_pro[6] = {
            hw_hdr3(0xE6u, 0xE6u, 0xE6u), kTransitionResume, kTransitionNext, kTransitionLength,
            hw_hdr1(0xE6u), kTransitionStart,
        };
        for (uint32_t cw : rast_pro) if (!cmd_put(*d, cw)) return false;
        if (!upload_m9x_pass(*d, *fs, fp.first_slot, fp.slot_count, 0x80000200u + p * 0x100u)) return false;

        uint32_t units = 0u;
        for (uint32_t u = 0; u < 4u; ++u) {
            if (fp.tex_mask & (1u << u)) units = u + 1u;
        }
        // Producer pass renders into record_vram; final pass renders into application colour targets.
        gpu::pipe::State pass_st = st;
        if (fp.writes_record && d->record_vram) {
            pass_st.color[0].mem.vram = d->record_vram;
            pass_st.blend[0].enable = false;
        }
        if (!emit_m9x_raster_state(*d, pass_st, units)) return false;

        // Consumer pass binds inter-pass route 0x74 -> record_vram and emits consumer marker 0x30 = 0!
        if (fp.reads_record && d->record_vram) {
            const uint32_t route_w[6] = {
                hw_hdr1(0x74u), 0x00000010u,
                hw_hdr2(0x78u, 0x79u), d->record_vram | kTagLocal, 0xEE190004u,
                hw_hdr1(0x30u),
            };
            for (uint32_t cw : route_w) if (!cmd_put(*d, cw)) return false;
            if (!cmd_put(*d, 0u)) return false;
        }

        const uint32_t rast_streams[] = {
            hw_hdr(0x88u, 0x89u, 0x8Au, 0xC1u), 0x0100DFF0u, 0xFE207FF8u, 0u, 0u,
            hw_hdr3(0x00u, 0x01u, 0x10u),
                (d->transient_vram + 0u * kTransientView) | kTagLocal,
                (d->transient_vram + 1u * kTransientView) | kTagLocal, 0x00100010u,
            hw_hdr3(0x02u, 0x03u, 0x11u),
                (d->transient_vram + 2u * kTransientView) | kTagLocal,
                (d->transient_vram + 3u * kTransientView) | kTagLocal, 0x00100006u,
        };
        for (uint32_t cw : rast_streams) if (!cmd_put(*d, cw)) return false;

        const uint32_t rast_draw_at = d->cmd_len;
        if (draw.indexed && st.ib.index_bytes == 2u) {
            const uint32_t ib_start = static_cast<uint32_t>(st.ib.mem.vram) + draw.first * 2u;
            const uint32_t ib_end   = ib_start + draw.count * 2u;
            if (!cmd_put(*d, kDrawIndexed16Hdr) ||
                !cmd_put(*d, ib_start | kTagLocal) ||
                !cmd_put(*d, ib_end | kTagLocal)) return false;
        } else {
            if (!cmd_put(*d, kDrawNumericHdr) ||
                !cmd_put(*d, draw.first) ||
                !cmd_put(*d, 0x20000000u | (draw.count & 0x0FFFFFFFu))) return false;
        }
        d->cmd_cpu[rast_len_idx] = abi::cpu_to_le32(kTransitionLength | ((rast_draw_at - (rast_len_idx - 3u)) & 0xFFFFu));
        for (uint32_t cw : epilogue) if (!cmd_put(*d, cw)) return false;
        if (fp.writes_record) {
            if (!cmd_put(*d, hw_hdr1(0xE6u)) || !cmd_put(*d, kTransitionRecord)) return false;
            const uint32_t split_tok = d->token_hw + (p + 1u) * 0x20u;
            if (!cmd_put(*d, hw_hdr2(0xE6u, 0xE3u)) || !cmd_put(*d, kE6Step) || !cmd_put(*d, split_tok) ||
                !cmd_put(*d, hw_hdr1(0x43u)) || !cmd_put(*d, split_tok)) return false;
        }
    }

    return cmd_submit(*d, false);
}

} // namespace fb::m9x
